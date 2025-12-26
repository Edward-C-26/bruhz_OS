FROM debian:bullseye-slim

RUN apt update && apt install -y libc6

COPY mkfs_ktfs /usr/local/bin/mkfs_ktfs
RUN chmod +x /usr/local/bin/mkfs_ktfs

WORKDIR /work
CMD ["/usr/local/bin/mkfs_ktfs"]