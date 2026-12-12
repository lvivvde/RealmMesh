import http.client
import sys
import time


def queue_metrics(port):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request("GET", "/metrics")
        response = connection.getresponse()
        if response.status != 200:
            sys.exit(f"queue metrics HTTP {response.status}")
        keys = ("tickets_issued_total ", "released_number ",
                "queue_length_est ", "admit_batches_total ")
        sample = {}
        for line in response.read().decode().splitlines():
            if line.startswith(keys):
                name, value = line.split()
                sample[name] = int(value)
        return sample
    finally:
        connection.close()


def observe(port, robots, limit):
    start = time.monotonic()
    full_since = None
    watermarks = [0]
    while time.monotonic() - start < 20:
        sample = queue_metrics(port)
        issued = sample["tickets_issued_total"]
        released = sample["released_number"]
        queued = sample["queue_length_est"]
        now = time.monotonic()
        if not watermarks[-1] <= released <= issued <= robots:
            sys.exit(f"invalid queue progress {sample}, previous {watermarks}")
        if not limit and released:
            sys.exit(f"unexpected release before Gateway startup {sample}")
        if issued != robots or queued != robots - released:
            full_since = None
        elif not limit:
            if full_since is None:
                full_since = now
            if now - full_since >= 2.1:
                print(f"no_gateway issued={issued} released=0 held_s={now-full_since:.3f}")
                return
        elif released > watermarks[-1]:
            print(f"queue issued={issued} released={released} queued={queued} "
                  f"elapsed_s={now-start:.3f}")
            batch = released - watermarks[-1]
            if batch > limit or (not watermarks[-1] and batch != limit):
                sys.exit(f"unexpected batch {batch}, limit {limit}, previous {watermarks}")
            watermarks.append(released)
            if released == robots:
                if sample["admit_batches_total"] != len(watermarks) - 1:
                    sys.exit(f"missed a batch, saw {watermarks}, final sample {sample}")
                return
        time.sleep(0.05)
    sys.exit(f"queue timed out, saw {watermarks}, last sample {sample}")


if __name__ == "__main__":
    observe(*map(int, sys.argv[1:]))
