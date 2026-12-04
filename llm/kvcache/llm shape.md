# GPT 模型结构图（含 Shape 标注）

下面用文字图示详细画出 gpt_ch04_with_kvcache.py 这个 GPT 模型的数据流，并标注每个矩阵运算前后的形状。

约定：`B = batch_size`，`T = num_tokens (seq_len)`，`E = emb_dim`，`V = vocab_size`，`H = n_heads`，`D = head_dim = E/H`。

---

## 一、整体结构（GPTModel）

```
输入: in_idx  Shape [B, T]
   │
   ▼
┌─────────────────────────────────────────────────────────────┐
│ tok_emb = nn.Embedding(V, E)                                │
│   in_idx [B, T] ──► tok_embeds [B, T, E]                    │
│                                                             │
│ pos_emb = nn.Embedding(context_length, E)                   │
│   arange(T) [T] ──► pos_embeds [T, E]                       │
│   (broadcast) ──► pos_embeds [B, T, E]                      │
│                                                             │
│ x = tok_embeds + pos_embeds   Shape [B, T, E]               │
│ x = drop_emb(x)               Shape [B, T, E]               │
└─────────────────────────────────────────────────────────────┘
   │  x [B, T, E]
   ▼
┌─────────────────────────────────────────────────────────────┐
│ trf_blocks = Sequential(TransformerBlock × n_layers)        │
│   每个 Block: 输入 [B, T, E] ──► 输出 [B, T, E]              │
│   (共 n_layers 个, 124M 配置下 n_layers = 12)                │
└─────────────────────────────────────────────────────────────┘
   │  x [B, T, E]
   ▼
┌─────────────────────────────────────────────────────────────┐
│ final_norm = LayerNorm(E)                                   │
│   x [B, T, E] ──► x [B, T, E]                               │
│                                                             │
│ out_head = nn.Linear(E, V, bias=False)                      │
│   x [B, T, E] ──► logits [B, T, V]                          │
└─────────────────────────────────────────────────────────────┘
   │
   ▼
输出: logits  Shape [B, T, V]  (每个token对下一个token预测的概率分布，推理阶段取最后一个token的预测向量，做softmax后得到下一个token是什么)
```

**124M 配置下的具体数值**：`V = 50257`，`context_length = 1024`，`E = 768`，`H = 12`，`n_layers = 12`，`D = 768/12 = 64`。

---

## 二、TransformerBlock 内部结构（Pre-Norm + 残差）

```
输入 x  Shape [B, T, E]
   │
   ├───────────────────────────┐ (shortcut)
   ▼                           │
┌─────────────────────┐        │
│ norm1 = LayerNorm   │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │  [B, T, E]                │
   ▼                           │
┌─────────────────────┐        │
│ att = MultiHeadAttn │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │  [B, T, E]                │
   ▼                           │
┌─────────────────────┐        │
│ drop_shortcut       │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │                           │
   ▼                           ▼
   x = x + shortcut   ◄────────┘
   │  [B, T, E]
   ├───────────────────────────┐ (shortcut)
   ▼                           │
┌─────────────────────┐        │
│ norm2 = LayerNorm   │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │  [B, T, E]                │
   ▼                           │
┌─────────────────────┐        │
│ ff = FeedForward    │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │  [B, T, E]                │
   ▼                           │
┌─────────────────────┐        │
│ drop_shortcut       │        │
│  [B,T,E] → [B,T,E]  │        │
└─────────────────────┘        │
   │                           │
   ▼                           ▼
   x = x + shortcut   ◄───────┘
   │  [B, T, E]
   ▼
输出 x  Shape [B, T, E]
```

**公式**：`x' = x + Attn(LN1(x))`，`x'' = x' + FFN(LN2(x'))`

---

## 三、MultiHeadAttention 内部结构（重点：Shape 变化）

```
输入 x  Shape [B, T, E]   (d_in = E = 768, d_out = E = 768)
   │
   ├──────────────┬──────────────┬──────────────┐
   ▼              ▼              ▼              │
 W_query        W_key          W_value          │
 Linear(E,E)    Linear(E,E)    Linear(E,E)      │
   │              │              │              │
   ▼              ▼              ▼              │
 queries        keys          values            │
 [B,T,E]        [B,T,E]        [B,T,E]          │
   │              │              │              │
   ▼              ▼              ▼              │
 view(B,T,H,D)  view(B,T,H,D)  view(B,T,H,D)    │
   │              │              │              │
   ▼              ▼              ▼              │
 transpose(1,2) transpose(1,2) transpose(1,2)   │
   │              │              │              │
   ▼              ▼              ▼              │
 queries        keys          values            │
 [B,H,T,D]      [B,H,T,D]      [B,H,T,D]        │
   │              │              │              │
   └──────┬───────┘              │              │
          ▼                      │              │
  attn_scores = queries @ keys.transpose(2,3)   │
  [B,H,T,D] @ [B,H,D,T] → [B,H,T,T]             │
          │                      │              │
          ▼                      │              │
  mask_bool = mask[:T,:T]        │              │
  (上三角 True, 来自 triu)        │              │
          │                      │              │
          ▼                      │              │
  attn_scores.masked_fill_       │              │
  (mask_bool, -inf)              │              │
  [B,H,T,T]                      │              │
          │                      │              │
          ▼                      │              │
  attn_weights = softmax(        │              │
     attn_scores / √D, dim=-1)   │              │
  [B,H,T,T]                      │              │
          │                      │              │
          ▼                      │              │
  attn_weights = dropout(...)    │              │
  [B,H,T,T]                      │              │
          │                      │              │
          └──────────┬───────────┘              │
                     ▼                          │
     context_vec = attn_weights @ values        │
     [B,H,T,T] @ [B,H,T,D] → [B,H,T,D]          │
                     │                          │
                     ▼                          │
     context_vec.transpose(1,2)                 │
     [B,H,T,D] → [B,T,H,D]                      │
                     │                          │
                     ▼                          │
     context_vec.contiguous().view(B,T,E)       │
     [B,T,H,D] → [B,T,E]                        │
                     │                          │
                     ▼                          │
     out_proj = Linear(E,E)                     │
     [B,T,E] → [B,T,E]                          │
                     │                          │
                     ▼                          │
          Output [B, T, E]  ◄───────────────────┘
```

**关键 Shape 变化汇总**：

| 步骤 | 操作                             | 输入 Shape              | 输出 Shape     |
| ---- | -------------------------------- | ----------------------- | -------------- |
| 1    | `W_query/W_key/W_value` 线性变换 | `[B,T,E(in)]`           | `[B,T,E(out)]` |
| 2    | `view(B,T,H,D)` 拆分多头         | `[B,T,E]`               | `[B,T,H,D]`    |
| 3    | `transpose(1,2)`                 | `[B,T,H,D]`             | `[B,H,T,D]`    |
| 4    | `Q @ K^T` 注意力分数             | `[B,H,T,D] × [B,H,D,T]` | `[B,H,T,T]`    |
| 5    | `masked_fill_` 因果掩码          | `[B,H,T,T]`             | `[B,H,T,T]`    |
| 6    | `softmax(·/√D)`                  | `[B,H,T,T]`             | `[B,H,T,T]`    |
| 7    | `dropout`                        | `[B,H,T,T]`             | `[B,H,T,T]`    |
| 8    | `attn_weights @ Vaule`           | `[B,H,T,T] × [B,H,T,D]` | `[B,H,T,D]`    |
| 9    | `transpose(1,2)`                 | `[B,H,T,D]`             | `[B,T,H,D]`    |
| 10   | `view(B,T,E)` 合并多头           | `[B,T,H,D]`             | `[B,T,E(out)]` |
| 11   | `out_proj` 输出投影              | `[B,T,E(out)]`          | `[B,T,E(out)]` |

其中 `D = head_dim = E / H = 768 / 12 = 64`，`H = num_heads = 12`。

**因果掩码示意**（T=4 时）：

```
mask = triu(ones(T,T), diagonal=1)
[[0, 1, 1, 1],
 [0, 0, 1, 1],
 [0, 0, 0, 1],
 [0, 0, 0, 0]]   → bool → True 位置填 -inf
```

softmax 后每行只在 `≤` 当前位置有非零权重，实现"看不到未来 token"。

---

## 四、LayerNorm 内部结构

```
输入 x  Shape [B, T, E]
   │
   ▼
mean = x.mean(dim=-1, keepdim=True)         [B, T, 1]
var  = x.var(dim=-1, keepdim=True)          [B, T, 1]
   │
   ▼
norm_x = (x - mean) / sqrt(var + eps)       [B, T, E]
   │
   ▼
输出 = scale * norm_x + shift               [B, T, E]
      (scale, shift 均为可学习参数 [E])
```

**公式**：`LN(x) = γ · (x - μ)/√(σ² + ε) + β`

---

## 五、FeedForward 内部结构

```
输入 x  Shape [B, T, E]
   │
   ▼
Linear(E, 4E)      [B,T,E] → [B,T,4E]     (升维)
   │
   ▼
GELU               [B,T,4E] → [B,T,4E]    (非线性激活)
   │
   ▼
Linear(4E, E)      [B,T,4E] → [B,T,E]     (降维)
   │
   ▼
输出 [B, T, E]
```

**GELU 公式**：`GELU(x) ≈ 0.5x(1 + tanh(√(2/π)(x + 0.044715x³)))`

---

## 六、generate_text_simple 自回归生成流程

```
初始 idx  Shape [B, T₀]     (T₀ = 4, "Hello, I am" 编码)
   │
   ▼
循环 max_new_tokens 次:
   │
   ├─► idx_cond = idx[:, -context_length:]      [B, min(T, context_length)]
   │
   ├─► logits = model(idx_cond)                 [B, T, V]
   │
   ├─► logits = logits[:, -1, :]                [B, V]   (只取最后一个 token 的预测)
   │
   ├─► idx_next = argmax(logits, dim=-1)        [B, 1]
   │
   └─► idx = cat((idx, idx_next), dim=1)        [B, T + 1]
   │
   ▼
输出 idx  Shape [B, T₀ + max_new_tokens]
```

**注意**：每次循环都把整个序列重新喂入模型，前面的 token 的 KV 被重复计算——这是 `generate_text_simple` 效率低的原因（后续章节会用 KV Cache 优化）。

---

## 七、完整数据流总览（124M 配置，B=1, T=4）

```
in_idx [1, 4]
  │
  ▼ Embedding
tok_embeds [1, 4, 768]  +  pos_embeds [4, 768] → x [1, 4, 768]
  │
  ▼ Dropout
x [1, 4, 768]
  │
  ▼ TransformerBlock × 12  (每层 [1,4,768] → [1,4,768])
  │     ├─ LN1 [1,4,768] → [1,4,768]
  │     ├─ MHA [1,4,768] → [1,4,768]
  │     │    ├─ Q,K,V 线性 [1,4,768]
  │     │    ├─ view+transpose [1,12,4,64]
  │     │    ├─ QK^T [1,12,4,4]
  │     │    ├─ mask+softmax [1,12,4,4]
  │     │    ├─ @V [1,12,4,64]
  │     │    ├─ transpose+view [1,4,768]
  │     │    └─ out_proj [1,4,768]
  │     ├─ + shortcut [1,4,768]
  │     ├─ LN2 [1,4,768] → [1,4,768]
  │     ├─ FFN [1,4,768] → [1,4,3072] → [1,4,768]
  │     └─ + shortcut [1,4,768]
  │
  ▼ final_norm [1, 4, 768]
  ▼ out_head Linear(768, 50257)
logits [1, 4, 50257]
  │
  ▼ 取最后一个时间步
logits[:, -1, :] [1, 50257]
  │
  ▼ argmax
idx_next [1, 1]
```

---

## 八、核心公式速查

| 组件       | 公式                                | Shape 变化                     |
| ---------- | ----------------------------------- | ------------------------------ |
| 词嵌入     | `tok_embeds = Embedding(in_idx)`    | `[B,T] → [B,T,E]`              |
| 位置嵌入   | `pos_embeds = Embedding(arange(T))` | `[T] → [T,E]`                  |
| 多头注意力 | `softmax(QK^T/√D + mask)·V`         | `[B,H,T,D] → [B,H,T,D]`        |
| 输出合并   | `Concat(heads)·W_O`                 | `[B,T,H,D] → [B,T,E]`          |
| LayerNorm  | `γ·(x-μ)/√(σ²+ε)+β`                 | `[B,T,E] → [B,T,E]`            |
| FFN        | `GELU(xW₁+b₁)W₂+b₂`                 | `[B,T,E] → [B,T,4E] → [B,T,E]` |
| 残差       | `x + Sublayer(LN(x))`               | `[B,T,E] → [B,T,E]`            |
| 输出头     | `x·W_out` (无 bias)                 | `[B,T,E] → [B,T,V]`            |

---

## 九、关键设计要点

1. **Pre-Norm 结构**：`x + Sublayer(LN(x))` 而非原始 Transformer 的 `LN(x + Sublayer(x))`，训练更稳定，是现代 LLM 标配。
2. **因果掩码**：`triu(ones, diagonal=1)` 生成上三角布尔矩阵，`masked_fill_(-inf)` + `softmax` 后未来位置权重为 0。
3. **多头拆分**：`view(B,T,H,D)` + `transpose(1,2)` 把 `E` 维隐式拆成 `H×D`，避免显式循环。
4. **权重不共享**：`tok_emb` 与 `out_head` 是独立参数（GPT-2 原版是共享的，此处未共享）。
5. **`out_head` 无 bias**：`nn.Linear(E, V, bias=False)`，减少参数量。
6. **`register_buffer(persistent=False)`**：mask 不保存到 `state_dict`，节省存储。

# 为什么要做 KV Cache 的 PD 分离（Prefill-Decode Disaggregation）

核心一句话：**Prefill 和 Decode 两个阶段的硬件瓶颈完全不同，绑在一起会互相拖累；拆开才能各自用最合适的硬件和并行策略，把 GPU 利用率拉满**。

## 先看 Prefill 和 Decode 的本质差异

| 维度              | Prefill（预填充）             | Decode（解码）                    |
| ----------------- | ----------------------------- | --------------------------------- |
| 输入              | 整个 prompt（T 个 token）     | 1 个 token                        |
| 计算              | 大矩阵乘法，**Compute-bound** | 小矩阵 × 大权重，**Memory-bound** |
| 主要瓶颈          | GPU 算力（FLOPS）             | 显存带宽（HBM Bandwidth）         |
| 并行度            | 高（T 个 token 可并行）       | 低（每步只有 1 个 token）         |
| 对 batch 的敏感度 | 大 batch 提升算力利用率       | 大 batch 提升带宽利用率           |
| 延迟要求          | **TTFT**（首 token 延迟）     | **TPOT**（每 token 延迟）         |
| KV Cache          | **产生**                      | **消费**                          |

**关键矛盾**：

- Prefill 希望 **大 batch、高算力**，把矩阵乘法喂满；
- Decode 希望 **低延迟、高带宽**，每步只算一点点但要把权重从 HBM 全读一遍。

如果把两者混在同一个 GPU 上跑：

- Prefill 的大计算会 **阻塞** Decode 的实时性（Decode 对延迟极敏感）；
- Decode 的小计算会 **浪费** Prefill 的算力（算力空转）；
- 两者对 batch size、并行策略、显存分配的需求冲突，**无法同时最优**。

## PD 分离的典型架构

```
┌─────────────────────────────────────────────────────────────┐
│                        全局调度器                            │
│  （决定请求路由、KV Cache 传输、负载均衡）                     │
└─────────────────────────────────────────────────────────────┘
         │                                    │
         ▼                                    ▼
┌─────────────────────┐              ┌─────────────────────┐
│   Prefill 节点池     │              │   Decode 节点池      │
│                     │              │                     │
│  ┌───────────────┐  │   RDMA       │  ┌───────────────┐  │
│  │ Prefill GPU   │  │◄────────────►│  │ Decode GPU    │  │
│  │               │  │  KV Cache    │  │               │  │
│  │ 输入: prompt  │  │  传输        │  │ 输入: 1 token │  │
│  │ 输出: KV Cache│  │              │  │ 输出: next    │  │
│  │ + 首 token    │  │              │  │ token         │  │
│  └───────────────┘  │              │  └───────────────┘  │
│                     │              │                     │
│  并行策略: TP       │              │  并行策略: TP + PP  │
│  硬件: 高 FLOPS     │              │  硬件: 高带宽       │
└─────────────────────┘              └─────────────────────┘
```

**工作流程**：

1. 请求到达 → 调度器分配给某个 Prefill 节点；
2. Prefill 节点计算 prompt，产生 KV Cache 和首 token；
3. KV Cache 通过 RDMA 传输到 Decode 节点；
4. Decode 节点接收 KV Cache，开始逐 token 生成；
5. 生成完成后返回结果。

# KV Cache 的存储位置

在 KV Cache 的 PD 分离架构下，**KV Cache 在 Prefill 节点（节点 A）生成，最终需要传输到 Decode 节点（节点 B）供其使用**。传输方式主要有 **Push（写）** 和 **Pull（读）** 两种模式，发起方和操作方式不同。Prefill 节点 A 的 KV 在传输完成后通常就被释放了，不会一直占着显存。

Prefill 节点（A）完成 prompt 计算后，KV Cache **首先存储在 A 的 GPU 显存中**。Decode 节点（B）需要这份数据才能开始逐 token 生成，因此必须通过高速网络（如 RDMA）将 KV Cache 从 A 搬到 B。

## Push（RDMA Write）模式：A 主动写

这是许多系统（如 SGLang 默认配置）采用的方式。

- **发起方**：**Prefill 节点 A**。
- **操作流程**：
  1.  Decode 节点 B 在初始化阶段，会将自己的 RDMA 连接信息和预分配好的 GPU 显存地址注册给 A。
  2.  A 完成 Prefill 计算并生成 KV Cache 后，**主动发起 RDMA Write 操作**，将 KV 数据直接写入 B 预先指定的 GPU 内存中。
  3.  传输完成后，B 会轮询或收到通知，得知数据已就绪，然后开始 Decode 阶段。
- **特点**：这种方式**消除了代理（Proxy）的串行化开销**，有助于降低首 token 延迟（TTFT），因为它可以让传输与 Prefill 的计算过程重叠进行。

## Pull（RDMA Read）模式：B 主动读

一些系统（如 vLLM 配合 NIXL 或早期配置）采用这种方式。

- **发起方**：**Decode 节点 B**。
- **操作流程**：
  1.  A 计算完 KV Cache 后，会通知 B 数据已准备好，并告知其在 A 上的位置信息。
  2.  B 在收到通知后，**主动发起 RDMA Read 操作**，从 A 的 GPU 显存中直接读取 KV Cache 数据到自己的显存中。
  3.  数据读取完成后，B 开始 Decode 阶段。
- **特点**：这种方式下，A 端的 CPU 参与较少（One-sided RDMA），但缺点是 B 必须等待 A 完成 Prefill 并收到通知后才能开始读取，这可能会增加首 token 延迟（TTFT）。

## 核心总结

无论哪种方式，核心都是利用 RDMA 的“单边操作”能力，让数据直接在 GPU 显存之间搬迁，绕过 CPU 和内核，从而获得极低的延迟和极高的带宽。选择 Push 还是 Pull，通常是在 **首 token 延迟（TTFT）** 和 **系统实现复杂度** 之间的权衡。
