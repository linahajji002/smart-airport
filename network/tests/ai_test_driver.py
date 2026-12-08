#!/usr/bin/env python3
import json
import os
import socketserver
import subprocess
import sys
import threading


PORT = 5051


class Handler(socketserver.StreamRequestHandler):
    mode = "valid"

    def handle(self):
        line = self.rfile.readline(4097)
        if not line:
            return
        if self.mode == "malformed":
            self.wfile.write(b'{"id":broken}\n')
            self.wfile.flush()
            return
        request = json.loads(line.decode("utf-8"))
        response = {
            "id": request["id"],
            "flight": request["flight"],
            "risk": 0.87,
            "inference_ms": 1.25,
            "ts": 123456789,
        }
        self.wfile.write((json.dumps(response, separators=(",", ":")) + "\n").encode())
        self.wfile.flush()


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def start_server(mode):
    handler = type("ModeHandler", (Handler,), {"mode": mode})
    server = Server(("127.0.0.1", PORT), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def run_client(binary, mode, expect_pass=True):
    env = os.environ.copy()
    env.update({
        "NET_MODE": "tcp",
        "NET_NODE": "0",
        "NODE_A_HOST": "127.0.0.1",
        "NODE_A_PORT": "5061",
        "NODE_B_HOST": "127.0.0.1",
        "NODE_B_PORT": str(PORT),
    })
    command = [binary, mode]
    if env.get("P5_TEST_SETARCH") == "1":
        command = ["/usr/bin/setarch", "x86_64", "-R"] + command
    result = subprocess.run(command, env=env, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=10)
    print(result.stdout, end="")
    if expect_pass and result.returncode != 0:
        raise SystemExit(result.returncode)
    if not expect_pass and result.returncode == 0:
        raise SystemExit("expected AI server-down request to fail")


def stop_server(server, thread):
    if server is None:
        return
    server.shutdown()
    server.server_close()
    thread.join(timeout=2)


def run_reconnect_client(binary):
    env = os.environ.copy()
    env.update({
        "NET_MODE": "tcp",
        "NET_NODE": "0",
        "NODE_A_HOST": "127.0.0.1",
        "NODE_A_PORT": "5061",
        "NODE_B_HOST": "127.0.0.1",
        "NODE_B_PORT": str(PORT),
    })
    command = [binary, "reconnect"]
    if env.get("P5_TEST_SETARCH") == "1":
        command = ["/usr/bin/setarch", "x86_64", "-R"] + command
    process = subprocess.Popen(
        command,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=1,
    )
    try:
        while True:
            line = process.stdout.readline()
            if not line:
                raise SystemExit("reconnect client exited before restart prompt")
            print(line, end="")
            if "waiting for peer restart" in line:
                break
        server, thread = start_server("valid")
        try:
            try:
                output, _ = process.communicate(timeout=10)
            except subprocess.TimeoutExpired as error:
                print(error.output or "", end="")
                raise
            print(output, end="")
            if process.returncode != 0:
                raise SystemExit(process.returncode)
        finally:
            stop_server(server, thread)
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()


def main():
    binary = sys.argv[1]
    server, thread = start_server("valid")
    try:
        run_client(binary, "concurrent")
    finally:
        stop_server(server, thread)

    server, thread = start_server("malformed")
    try:
        run_client(binary, "malformed")
    finally:
        stop_server(server, thread)

    run_client(binary, "down")
    run_reconnect_client(binary)
    print("ai_test_driver: PASS cases=three_concurrent,malformed_json,"
          "fast_fail_under_1ms,background_reconnect_after_restart")


if __name__ == "__main__":
    main()
