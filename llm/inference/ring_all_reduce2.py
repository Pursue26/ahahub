# ============================================================
# 多机多卡 Ring All-Reduce（2 机 × 4 卡 = 8 卡），分层实现
# 向量长 8，切 8 段，每机 4 卡 Reduce-Scatter 后每卡持 2 段
# ============================================================

N_GPU_PER_NODE = 4
N_NODE = 2
VEC_LEN = 8  # 8 段，每段 1 元素
SEG_PER_GPU = VEC_LEN // N_GPU_PER_NODE  # 每卡持 2 段

# 构造初始数据：node[m][g][j] = m*100 + g*10 + j
nodes = [[[m * 100 + g * 10 + j for j in range(VEC_LEN)]
          for g in range(N_GPU_PER_NODE)] for m in range(N_NODE)]

nodes_init = [[row[:] for row in node] for node in nodes]


def show(tag):
    print(f"\n===== {tag} =====")
    for m in range(N_NODE):
        for g in range(N_GPU_PER_NODE):
            print(f"  Node{m} GPU{g}: {nodes[m][g]}")


show("初始")

# ------------------------------------------------------------
# ① 机内 Reduce-Scatter（每机内部，N_gpu-1 = 3 步）
#    8 段拆成两个 4 段环并行：环0 = 段0~3，环1 = 段4~7
#    3 步后 GPU g 持段 (g+1)%4 和段 (g+1)%4+4 的完整局部和
# ------------------------------------------------------------
for m in range(N_NODE):  # 机间
    for k in range(N_GPU_PER_NODE - 1):  # 机内 3 步
        for i in range(N_GPU_PER_NODE):
            src = i
            dst = (i + 1) % N_GPU_PER_NODE
            for base in [0, N_GPU_PER_NODE]:  # 列表：环 0 的段、环 1 的段
                frag = base + (i - k) % N_GPU_PER_NODE
                nodes[m][dst][frag] += nodes[m][src][frag]  # 累积

show("① 机内 Reduce-Scatter 后：GPU g 持段 (g+1)%4 与段 (g+1)%4+4 的局部和")

# ------------------------------------------------------------
# ② 跨机 All-Reduce：对应卡点对点，交换各自持有的 2 段并求和
#    ① 后 GPU g 持段 (g+1)%4 与段 (g+1)%4+4
# ------------------------------------------------------------
for g in range(N_GPU_PER_NODE):
    for frag in [(g + 1) % N_GPU_PER_NODE,
                 (g + 1) % N_GPU_PER_NODE + N_GPU_PER_NODE]:
        nodes[0][g][frag] += nodes[1][g][frag]
        nodes[1][g][frag] = nodes[0][g][frag]   # 两边都拿到全局和

show("② 跨机 All-Reduce 后：GPU g 持段 (g+1)%4 与段 (g+1)%4+4 的全局和")

# ------------------------------------------------------------
# ③ 机内 All-Gather（每机内部，N_gpu-1 = 3 步）
#    起点与 ① 完全一致：GPU g 持段 (g+1)%4 和段 (g+1)%4+4
#    AG 公式：frag = base + (i+1-k)%4（发自己当前持有的段）
# ------------------------------------------------------------
for m in range(N_NODE):  # 机间
    for k in range(N_GPU_PER_NODE - 1):  # 机内 3 步
        for i in range(N_GPU_PER_NODE):
            src = i
            dst = (i + 1) % N_GPU_PER_NODE
            for base in [0, N_GPU_PER_NODE]:  # 列表：环 0 的段、环 1 的段
                frag = base + (i + 1 - k) % N_GPU_PER_NODE
                nodes[m][dst][frag] = nodes[m][src][frag]  # 转移（不累积）

show("③ 机内 All-Gather 后（每卡 8 段全局和）")

# ------------------------------------------------------------
# 校验：8 卡应完全一致，且等于逐元素全局和
# ------------------------------------------------------------
expected = [sum(nodes_init[m][g][j] for m in range(N_NODE)
                for g in range(N_GPU_PER_NODE)) for j in range(VEC_LEN)]
for m in range(N_NODE):
    for g in range(N_GPU_PER_NODE):
        assert nodes[m][g] == expected, f"Node{m} GPU{g} 不一致"
print(f"\n✓ 全部 8 卡一致，全局和 = {expected}")

# ✓ 全部 8 卡一致，全局和 = [520, 528, 536, 544, 552, 560, 568, 576]
