node = [[1, 2, 3, 4], [5, 6, 7, 8], [9, 10, 11, 12], [13, 14, 15, 16]]

# Step1: Reduce-Scatter
for k in range(0, 3):
    for i in range(0, 4):
        src_gpu_id = i
        dest_gpu_id = (i + 1) % 4
        frag_id = (i - k + 4) % 4
        print(
            f"Send GPU {src_gpu_id} fragment {frag_id} with value {node[src_gpu_id][frag_id]} to GPU {dest_gpu_id}")
        node[dest_gpu_id][frag_id] += node[src_gpu_id][frag_id]
        print(
            f"After receive, GPU {dest_gpu_id} fragment {frag_id} value {node[dest_gpu_id][frag_id]}")
print(f"Step1: Reduce-Scatter = {node}")

# Step2: All-Gather
for k in range(0, 3):
    for i in range(0, 4):
        src_gpu_id = i
        dest_gpu_id = (i + 1) % 4
        frag_id = (i + 5 - k) % 4
        node[dest_gpu_id][frag_id] = node[src_gpu_id][frag_id]
print(f"Step2: All-Gather = {node}")

# Step1: Reduce-Scatter = [[1, 32, 29, 20], [6, 6, 36, 28], [15, 16, 11, 40], [28, 30, 26, 16]]
# Step2: All-Gather = [[28, 32, 36, 40], [28, 32, 36, 40], [28, 32, 36, 40], [28, 32, 36, 40]]
