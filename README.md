# Concurrent Animation Server

A concurrent client-server application written in C for processing animation commands from multiple users. The system uses POSIX signals and named pipes for client registration and bidirectional communication, with a fixed-size worker thread pool for parallel request execution.

This repository is an independently adapted portfolio version of a systems programming project completed during my Software Engineering degree. It has been reorganised and documented for public demonstration, and excludes the original assignment specification, supplied library files, marking materials and provided tests.

## Features

- Multi-client server with a configurable fixed-size worker thread pool
- Client registration using POSIX signals
- Bidirectional communication through named pipes (FIFOs)
- Thread-safe task queue with mutex and condition-variable synchronisation
- Authentication and account validation from a local user file
- RPC command parsing, validation and structured error responses
- Ordered responses for each client despite parallel task execution
- Shared canvas access and synchronisation barriers
- Graceful and unexpected client-disconnection handling
- Automated tests for parsing, FIFO setup, request flow and server behaviour

## Technologies

- C11
- POSIX threads
- POSIX signals
- Named pipes (FIFOs)
- `poll()`-based event handling
- Make
- Linux

## Project structure

```text
.
├── include/            Public and internal headers
├── src/                Client, server, RPC and queue implementations
├── tests/              Automated tests and test runner
├── Makefile            Build and test targets
└── .gitignore          Generated-file exclusions
```

## Build requirements

The project was originally developed against an external animation-rendering library. That dependency and its documentation are not included in this public repository.

To build the complete server, provide a compatible library using this layout:

```text
libanimate/
├── include/animate/animate.h
└── lib/libanimate.a
```

Then run:

```bash
make
```

This produces:

```text
animate_server
animate_client
```

## Running the programs

Start the server with a fixed worker-thread count:

```bash
./animate_server 4
```

The server prints its process identifier. Start a client using that identifier:

```bash
./animate_client <server-pid>
```

A `users.txt` file is required beside the server executable for authentication. Each line contains a username and integer balance:

```text
alex 10
sam 5
```

## Testing

With the external rendering dependency installed, run:

```bash
make test
```

To remove generated files:

```bash
make clean
```

## Design highlights

The main event loop monitors registered clients without creating a thread per connection. Incoming commands are converted into tasks and placed into a shared queue. A fixed worker pool processes tasks concurrently, while per-client sequence numbers ensure responses are written in request order. Shared resources are protected with mutexes, and barrier requests coordinate users working with the same canvas.

## Portfolio note

This repository is a cleaned portfolio version of a systems programming project completed during my Software Engineering degree. Assessment instructions, supplied binaries, supplied documentation and marking materials are not included.
