def run_loop(iterations: int) -> tuple[int, int]:
    s = 42
    acc = 0
    for _ in range(1, iterations + 1):
        s = (s * 1664525 + 1013904223) % 2147483647
        acc = (acc + s) % 1000000007
    return s, acc


if __name__ == "__main__":
    state, acc = run_loop(2000000)
    print(f"state={state} acc={acc}")
