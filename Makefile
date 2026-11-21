# Makefile - Top-level shortcuts. The real builds live in src/sys and web/.
#
#   make kernel   build src/sys/kernel.elf
#   make run      boot locally (shell on the first pty)
#   make shell    boot locally with the shell on this terminal
#   make web      prepare and serve the Web OS on http://localhost:8080
#   make docs     build Doxygen HTML into docs/html

.PHONY: kernel run shell web docs clean-docs

kernel:
	$(MAKE) -C src/sys kernel.elf

run shell:
	$(MAKE) -C src/sys $@

web:
	$(MAKE) -C web serve

# Uses a local doxygen if installed (brew install doxygen graphviz),
# otherwise runs it in Docker.
docs:
	@mkdir -p docs
	@if command -v doxygen >/dev/null && command -v dot >/dev/null; then \
		doxygen Doxyfile; \
	else \
		docker run --rm -v "$(CURDIR):/src" -w /src debian:bookworm-slim sh -c \
			'apt-get update -qq && apt-get install -y -qq doxygen graphviz >/dev/null && doxygen Doxyfile'; \
	fi
	@echo "Docs: $(CURDIR)/docs/html/index.html ($$(wc -l < docs/warnings.log | tr -d ' ') warnings in docs/warnings.log)"

clean-docs:
	rm -rf docs
