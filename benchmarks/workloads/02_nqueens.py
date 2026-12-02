def solve_nqueens(n: int) -> int:
    cols = [False] * n
    diag1 = [False] * (2 * n + 1)
    diag2 = [False] * (2 * n + 1)
    total = [0]

    def backtrack(row: int) -> int:
        if row == n:
            total[0] += 1
            return 0
        for col in range(n):
            d1 = row - col + n
            d2 = row + col
            if not cols[col] and not diag1[d1] and not diag2[d2]:
                cols[col] = True
                diag1[d1] = True
                diag2[d2] = True
                backtrack(row + 1)
                cols[col] = False
                diag1[d1] = False
                diag2[d2] = False
        return 0

    backtrack(0)
    return total[0]


if __name__ == "__main__":
    last_sols = 0
    checksum = 0
    for _ in range(1, 26):
        last_sols = solve_nqueens(8)
        checksum += last_sols
    print(f"solutions={last_sols} runs=25 checksum={checksum}")
