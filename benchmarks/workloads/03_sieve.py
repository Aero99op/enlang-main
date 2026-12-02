def sieve_primes(limit: int) -> list[int]:
    flags = [True] * (limit + 1)
    flags[0] = False
    flags[1] = False

    p = 2
    while p * p <= limit:
        if flags[p]:
            mult = p * p
            while mult <= limit:
                flags[mult] = False
                mult += p
        p += 1

    count = 0
    total = 0
    last_p = 0
    for i in range(2, limit + 1):
        if flags[i]:
            count += 1
            total += i
            last_p = i
    return [count, total, last_p]


if __name__ == "__main__":
    res = sieve_primes(100000)
    print(f"count={res[0]} sum={res[1]} last={res[2]}")
