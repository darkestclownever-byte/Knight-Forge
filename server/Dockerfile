FROM gcc:14-bookworm AS build
WORKDIR /src
COPY server/chess_server.c /src/server/chess_server.c
COPY app/src/main/cpp/chess_engine.c /src/app/src/main/cpp/chess_engine.c
COPY app/src/main/cpp/chess_engine.h /src/app/src/main/cpp/chess_engine.h
RUN gcc -O2 -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wshadow \
    -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE \
    /src/server/chess_server.c /src/app/src/main/cpp/chess_engine.c \
    -pie -Wl,-z,relro -Wl,-z,now -pthread -o /usr/local/bin/knightforge-server

FROM debian:bookworm-slim
RUN useradd --system --no-create-home --uid 10001 chess
COPY --from=build /usr/local/bin/knightforge-server /usr/local/bin/knightforge-server
ENV CHESS_BIND=0.0.0.0
ENV CHESS_PORT=8080
EXPOSE 8080
USER 10001:10001
ENTRYPOINT ["/usr/local/bin/knightforge-server"]
