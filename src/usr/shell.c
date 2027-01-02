/**
 * @file shell.c
 * @brief LUX OS shell
 *
 * Reads a command line, splits it into arguments and runs it. Commands are looked
 * up in the current directory first, then in /bin. Supports:
 *
 *   cmd args...        run a program (fork + exec + wait)
 *   cmd > file         send output to file (replacing it)
 *   cmd >> file        append output to file
 *   cmd < file         read input from file
 *   "quoted words"     one argument containing spaces
 *
 * Built-in commands: cd, pwd, echo, help, exit.
 *
 * The terminal is file descriptor 2 (CONSOLE_FD), which the C library's printf
 * and getsn use; fds 0 and 1 are copies of it so programs can also use them as
 * standard input and output. Redirecting output replaces fds 1 and 2.
 *
 * The first shell (started by the kernel with no arguments) supervises: it runs the
 * interactive shell as a child and starts a new one whenever that child exits, so
 * `exit` never ends the kernel's main process.
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "fsinfo.h"
#include "io.h"
#include "util.h"

#define LINE_MAX    256     ///< longest command line
#define ARGS_MAX    16      ///< most words in a command
#define PATH_BUF    256     ///< size of path buffers

/** @brief Parsed command line */
struct command {
    int argc;                   ///< number of words
    char * argv[ARGS_MAX + 1];  ///< the words, then NULL
    char * out_file;    ///< > or >> target
    int append;         ///< 1 for >>
    char * in_file;     ///< < source
    char buf[2 * LINE_MAX]; ///< the words, each null-terminated (at most one NUL per input char)
};

static void run_shell(void);
static int parse_line(const char * line, struct command * cmd);
static int find_program(const char * name, char * path, size_t pathsz);
static void run_command(struct command * cmd);
static int apply_redirects(struct command * cmd);
static int run_builtin_in_child(struct command * cmd);
static void print_help(void);

/**
 * Entry point. Opens the terminal if needed, then either supervises (first shell)
 * or runs interactively (nested shell).
 *
 * @param argc Number of arguments (0 when started by the kernel)
 * @param argv Arguments
 */
void main(int argc, char ** argv) {
    // the kernel starts the first shell without any open files
    _devopen(CONSOLE_FD, "uart", 1);
    _iodup(CONSOLE_FD, 0);
    _iodup(CONSOLE_FD, 1);

    if (argc > 0) {
        run_shell();
        return;
    }

    // first shell: keep an interactive shell running
    for (;;) {
        int pid = _fork();
        if (pid == 0) {
            run_shell();
            _exit();
        }
        if (pid < 0) {
            printf("shell: cannot start: %s\n", error_message(pid));
            run_shell(); // run in this process as a last resort
        }
        _wait(pid);
        printf("\n");
    }
}

/**
 * Reads and runs commands until `exit`
 */
static void run_shell(void) {
    char line[LINE_MAX];
    char cwd[PATH_BUF];
    struct command cmd;

    printf("Starting LUX OS shell. Type 'help' for commands.\n");

    for (;;) {
        if (_fsgetcwd(cwd, sizeof(cwd)) < 0)
            strncpy(cwd, "?", sizeof(cwd));
        printf("LUX OS:%s> ", cwd);
        getsn(line, sizeof(line));

        if (parse_line(line, &cmd) < 0 || cmd.argc == 0)
            continue;

        // built-ins that change the shell itself run here
        if (strcmp(cmd.argv[0], "exit") == 0)
            return;
        if (strcmp(cmd.argv[0], "cd") == 0) {
            const char * dir = (cmd.argc > 1) ? cmd.argv[1] : "/";
            int result = _fschdir(dir);
            if (result < 0)
                printf("cd: %s: %s\n", dir, error_message(result));
            continue;
        }

        run_command(&cmd);
    }
}

/**
 * Splits a line into words and redirections. Words are separated by spaces;
 * double quotes group a word containing spaces. ">", ">>" and "<" may be written
 * with or without spaces around them. Words are copied into cmd->buf.
 *
 * @param line Line to parse
 * @param cmd Parsed result
 *
 * @return int: 0 on success, -1 on a syntax error (already reported)
 */
static int parse_line(const char * line, struct command * cmd) {
    const char * p = line;
    char * out;

    memset(cmd, 0, sizeof(*cmd));
    out = cmd->buf;

    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '\0')
            break;

        // redirection operator
        int redirect = 0; // 1 = >, 2 = >>, 3 = <
        if (p[0] == '>' && p[1] == '>') {
            redirect = 2;
            p += 2;
        } else if (p[0] == '>') {
            redirect = 1;
            p += 1;
        } else if (p[0] == '<') {
            redirect = 3;
            p += 1;
        }
        if (redirect) {
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p == '\0' || *p == '>' || *p == '<') {
                printf("shell: missing file name after redirection\n");
                return -1;
            }
        }

        // copy one word, honouring double quotes
        char * word = out;
        int quoted = 0;
        while (*p != '\0' && (quoted || (*p != ' ' && *p != '\t' && *p != '>' && *p != '<'))) {
            if (*p == '"')
                quoted = !quoted;
            else
                *out++ = *p;
            p++;
        }
        if (quoted) {
            printf("shell: missing closing quote\n");
            return -1;
        }
        *out++ = '\0';

        if (redirect == 1 || redirect == 2) {
            cmd->out_file = word;
            cmd->append = (redirect == 2);
        } else if (redirect == 3) {
            cmd->in_file = word;
        } else {
            if (cmd->argc == ARGS_MAX) {
                printf("shell: too many arguments (max %d)\n", ARGS_MAX);
                return -1;
            }
            cmd->argv[cmd->argc++] = word;
        }
    }

    cmd->argv[cmd->argc] = NULL;
    return 0;
}

/**
 * Finds the program to run for a command name: a name containing '/' is used as
 * given, otherwise the current directory is tried first, then /bin.
 *
 * @param name Command name
 * @param path Buffer for the path of the program
 * @param pathsz Size of path
 *
 * @return int: 0 if a regular file was found, -ENOENT otherwise
 */
static int find_program(const char * name, char * path, size_t pathsz) {
    struct fsinfo info;

    if (strchr(name, '/') != NULL) {
        snprintf(path, pathsz, "%s", name);
        return (_fsstat(path, &info) == 0 && info.type == FSINFO_TYPE_FILE) ? 0 : -ENOENT;
    }

    snprintf(path, pathsz, "%s", name);
    if (_fsstat(path, &info) == 0 && info.type == FSINFO_TYPE_FILE)
        return 0;

    snprintf(path, pathsz, "/bin/%s", name);
    if (_fsstat(path, &info) == 0 && info.type == FSINFO_TYPE_FILE)
        return 0;

    return -ENOENT;
}

/**
 * Runs one command in a child process and waits for it
 *
 * @param cmd Parsed command
 */
static void run_command(struct command * cmd) {
    char path[PATH_BUF];
    int is_builtin = (strcmp(cmd->argv[0], "echo") == 0 || strcmp(cmd->argv[0], "pwd") == 0 ||
                      strcmp(cmd->argv[0], "help") == 0);

    if (!is_builtin && find_program(cmd->argv[0], path, sizeof(path)) < 0) {
        printf("%s: command not found\n", cmd->argv[0]);
        return;
    }

    int pid = _fork();
    if (pid < 0) {
        printf("shell: fork failed: %s\n", error_message(pid));
        return;
    }

    if (pid == 0) {
        // child: set up redirections, then become the program
        if (apply_redirects(cmd) < 0)
            _exit();
        if (is_builtin) {
            run_builtin_in_child(cmd);
            _exit();
        }
        int fd = _fsopen(-1, path);
        if (fd < 0) {
            printf("%s: %s\n", path, error_message(fd));
            _exit();
        }
        int result = _exec(fd, cmd->argc, cmd->argv);
        printf("%s: cannot run: %s\n", path, error_message(result));
        _exit();
    }

    _wait(pid);
}

/**
 * Applies the command's redirections to the current (child) process
 *
 * @param cmd Parsed command
 *
 * @return int: 0 on success, -1 on failure (already reported)
 */
static int apply_redirects(struct command * cmd) {
    int result;

    if (cmd->in_file) {
        int fd = _fsopen(-1, cmd->in_file);
        if (fd < 0) {
            printf("%s: %s\n", cmd->in_file, error_message(fd));
            return -1;
        }
        _iodup(fd, 0);
        _close(fd);
    }

    if (cmd->out_file) {
        if (!cmd->append) {
            // > replaces the file
            result = _fsdelete(cmd->out_file);
            if (result < 0 && result != -ENOENT) {
                printf("%s: %s\n", cmd->out_file, error_message(result));
                return -1;
            }
        }
        result = _fscreate(cmd->out_file);
        if (result < 0 && !(cmd->append && result == -EEXIST)) {
            printf("%s: %s\n", cmd->out_file, error_message(result));
            return -1;
        }
        int fd = _fsopen(-1, cmd->out_file);
        if (fd < 0) {
            printf("%s: %s\n", cmd->out_file, error_message(fd));
            return -1;
        }
        if (cmd->append) {
            unsigned long long end = 0;
            _ioctl(fd, IOCTL_GETEND, &end);
            _ioctl(fd, IOCTL_SETPOS, &end);
        }
        // programs print to the console fd (2) as well as stdout (1)
        _iodup(fd, 1);
        _iodup(fd, CONSOLE_FD);
        _close(fd);
    }
    return 0;
}

/**
 * Runs a built-in that only produces output (so it can be redirected)
 *
 * @param cmd Parsed command
 *
 * @return int: 0
 */
static int run_builtin_in_child(struct command * cmd) {
    if (strcmp(cmd->argv[0], "echo") == 0) {
        for (int i = 1; i < cmd->argc; i++)
            printf("%s%s", (i > 1) ? " " : "", cmd->argv[i]);
        printf("\n");
    } else if (strcmp(cmd->argv[0], "pwd") == 0) {
        char cwd[PATH_BUF];
        if (_fsgetcwd(cwd, sizeof(cwd)) >= 0)
            printf("%s\n", cwd);
    } else if (strcmp(cmd->argv[0], "help") == 0) {
        print_help();
    }
    return 0;
}

/**
 * Prints the built-in commands and the programs in /bin
 */
static void print_help(void) {
    struct fsinfo info;

    printf("Built-in commands:\n");
    printf("  cd [dir]      change directory (default /)\n");
    printf("  pwd           print the current directory\n");
    printf("  echo words    print words\n");
    printf("  help          show this help\n");
    printf("  exit          leave this shell\n");
    printf("Redirection: cmd > file, cmd >> file, cmd < file\n");
    printf("Programs in /bin:");
    for (int i = 0; _fsreaddir("/bin", i, &info) == 0; i++) {
        if (info.type == FSINFO_TYPE_FILE)
            printf(" %s", info.name);
    }
    printf("\nOther programs in /: run them by name, e.g. trek_cp2\n");
}
