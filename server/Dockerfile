FROM gcc:14-bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends libssl-dev libsqlite3-dev libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY server/chess_server.c /src/server/chess_server.c
COPY app/src/main/cpp/chess_engine.c /src/app/src/main/cpp/chess_engine.c
COPY app/src/main/cpp/chess_engine.h /src/app/src/main/cpp/chess_engine.h
RUN gcc -O2 -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wshadow \
    -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE \
    /src/server/chess_server.c /src/app/src/main/cpp/chess_engine.c \
    -pie -Wl,-z,relro -Wl,-z,now -pthread -lcurl -lcrypto -lsqlite3 \
    -o /usr/local/bin/knightforge-server

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    libssl3 libsqlite3-0 libcurl4 ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home --uid 10001 chess \
    && mkdir -p /var/lib/knightforge \
    && chown 10001:10001 /var/lib/knightforge
COPY --from=build /usr/local/bin/knightforge-server /usr/local/bin/knightforge-server
COPY server/data/puzzles.tsv /usr/local/share/knightforge/puzzles.tsv
ENV CHESS_BIND=0.0.0.0
ENV CHESS_PORT=8080
ENV CHESS_DB_PATH=/var/lib/knightforge/knightforge.sqlite3
ENV CHESS_PUZZLE_FILE=/usr/local/share/knightforge/puzzles.tsv
VOLUME ["/var/lib/knightforge"]
EXPOSE 8080
USER 10001:10001
ENTRYPOINT ["/usr/local/bin/knightforge-server"]
