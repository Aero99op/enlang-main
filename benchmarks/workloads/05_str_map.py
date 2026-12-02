def run_str_map(ops: int) -> tuple[int, int, int]:
    table: dict[str, str] = {}
    checksum = 0
    hits = 0
    for i in range(ops):
        slot = i % 4096
        key = "k_" + str(slot)
        val = "v_" + str(i) + "_" + str((i * 7) % 997)
        if key in table:
            hits += 1
            checksum = (checksum + len(table[key])) % 1000000007
        table[key] = val
        checksum = (checksum + len(val)) % 1000000007
    return len(table), hits, checksum


if __name__ == "__main__":
    entries, hits, checksum = run_str_map(30000)
    print(f"entries={entries} hits={hits} checksum={checksum}")
