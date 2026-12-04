# This file collects all the relevant code that we covered thus far
# throughout Chapters 3-4.
# This file can be run as a standalone script.

import time
import tiktoken
import torch
import torch.nn as nn


#####################################
# Chapter 3
#####################################
class MultiHeadAttention(nn.Module):
    # Multi Head Attention 多头注意力层
    # MultiHead(Q, K, V) = Concat(head1,head2,...,headn) * Wo
    # 其中每个头（这里输入的 Q_i, K_i, V_i 是被多头分割过的）：
    #       head_i = Attention(Q_i, K_i, V_i) = softmax[(Q_i x (K_i)^T) / (d_k)^0.5] x V_i
    # Q_i, K_i, V_i 是线性变换：
    #       Q_i, K_i, V_i = X x W_i{Q, K, V}，X 是输入序列
    def __init__(self, d_in, d_out, context_length, dropout, num_heads, qkv_bias=False):
        super().__init__()
        assert d_out % num_heads == 0, "d_out must be divisible by num_heads"

        self.d_out = d_out
        self.num_heads = num_heads
        self.head_dim = d_out // num_heads  # 降低投影维度以匹配所需的输出维度

        self.W_query = nn.Linear(d_in, d_out, bias=qkv_bias) # W_Q 权重参数
        self.W_key = nn.Linear(d_in, d_out, bias=qkv_bias)   # W_K 权重参数
        self.W_value = nn.Linear(d_in, d_out, bias=qkv_bias) # W_V 权重参数
        self.out_proj = nn.Linear(d_out, d_out)  # Linear layer to combine head outputs
        self.dropout = nn.Dropout(dropout)

        # 创建了一个因果掩码（Causal Mask）的上三角矩阵
        # 用于确保自注意力机制中每个 token 只能看到当前及之前的 token，不能"偷看"未来的 token
        self.register_buffer(
            "mask", # 属性名
            torch.triu(torch.ones(context_length, context_length), diagonal=1), # 属性值
            persistent=False # 是否保存到状态字典
        )

        ####################################################
        # NEW
        self.register_buffer("cache_k", None, persistent=False)
        self.register_buffer("cache_v", None, persistent=False)
        self.ptr_current_pos = 0 # 记录当前处理的 token 是第几个
        ####################################################

    # Shape: 
    # 对于初始提问序列：入参是 idx (b, num_tokens, d_in)
    # 对于后续逐 token 预测：入参是 next_idx (b, 1, d_in)
    # 参考函数 generate_text_simple_cached
    def forward(self, x, use_cache=False):
        b, num_tokens, d_in = x.shape # 开启 KVCache 后，token 预测阶段 num_tokens 恒为 1

        # 对输入分别进行线性变换，即 Q_i, K_i, V_i = X x W_i{Q, K, V}
        keys_new = self.W_key(x)  # Shape: (b, num_tokens, d_out)
        values_new = self.W_value(x)
        # 进入 token 预测阶段后，Q 的 num_tokens 也是 1，这是合理的，因为此时只需要用当前
        # 这个 token 的 Q 来计算注意力得分、获取对应 V —— 即在不使用 KVCache 时的得分矩阵和 V 矩阵的最后一行
        # （前面 N - 1 行注意力得分，已经在前面的预测中完成使命了，后续也不会用到了、不用计算了）
        queries = self.W_query(x)

        # We implicitly split the matrix by adding a `num_heads` dimension
        # Unroll last dim: (b, num_tokens, d_out) -> (b, num_tokens, num_heads, head_dim)
        # 分割成多个头：有 self.num_heads * self.head_dim == self.d_out
        keys_new = keys_new.view(b, num_tokens, self.num_heads, self.head_dim)
        values_new = values_new.view(b, num_tokens, self.num_heads, self.head_dim)
        queries = queries.view(b, num_tokens, self.num_heads, self.head_dim)

        ####################################################
        # NEW
        # 如果开启了 KVCache，则缓存（追加）上一个 token 的 KV 值到 KVCache 列表中
        if use_cache:
            if self.cache_k is None:
                self.cache_k, self.cache_v = keys_new, values_new
            else:
                self.cache_k = torch.cat([self.cache_k, keys_new], dim=1)
                self.cache_v = torch.cat([self.cache_v, values_new], dim=1)
            keys, values = self.cache_k, self.cache_v
        else:
            keys, values = keys_new, values_new
        ####################################################

        # 在这之后使用的 KV 就是融合 Cache 后的全部 KV 矩阵

        # Transpose: (b, num_tokens, num_heads, head_dim) -> (b, num_heads, num_tokens, head_dim)
        # 转置以便于计算
        keys = keys.transpose(1, 2)
        queries = queries.transpose(1, 2)
        values = values.transpose(1, 2)

        # Compute scaled dot-product attention (aka self-attention) with a causal mask
        # 计算注意力分数：Q @ K^T
        # (b, num_heads, num_tokens, head_dim) @ (b, num_heads, head_dim, num_tokens) -> 
        # (b, num_heads, num_tokens, num_tokens)，即对每个头做点积计算注意力分数（后两维）
        attn_scores = queries @ keys.transpose(2, 3)  # Dot product for each head

        ####################################################
        # NEW
        num_tokens_Q = queries.shape[-2] # 当前查询的 token 数量（在预测阶段为 1）
        num_tokens_K = keys.shape[-2] # 所有键的 token 数量（包括缓存）
        if use_cache:
            mask_bool = self.mask.bool()[
                self.ptr_current_pos:self.ptr_current_pos + num_tokens_Q, :num_tokens_K
            ] # 只取当前最后一行（最新 token）的前 num_tokens_K 列
            self.ptr_current_pos += num_tokens_Q # 更新指针：不断累加 tokens 数量
        ####################################################
        # Original mask truncated to the number of tokens and converted to boolean
        else:
            mask_bool = self.mask.bool()[:num_tokens_Q, :num_tokens_K]

        # Use the mask to fill attention scores
        # 进行 mask，让前面的 tokens 无法关注到后续的 tokens
        # 该操作将 mask_bool 中为 True（主对角线上方）的位置设置为负无穷（在 softmax 后为零 - 即不被关注），
        # 并将与 mask_bool 中值为 -inf 有相同坐标的 attn_scores 坐标下的值替换为 -inf
        attn_scores.masked_fill_(mask_bool, -torch.inf)

        # 缩放注意力得分：softmax(Q @ K^T) / √d_k
        attn_weights = torch.softmax(attn_scores / keys.shape[-1]**0.5, dim=-1)
        attn_weights = self.dropout(attn_weights)

        # Shape: (b, num_tokens, num_heads, head_dim)
        # 按得分对 V 加权：
        #       Attention(Q_i, K_i, V_i) = attn_weights @ values，Shape (b, num_heads, num_tokens, head_dim)
        # 然后，转置回来：
        #       Shape (b, num_tokens, num_heads, head_dim)
        context_vec = (attn_weights @ values).transpose(1, 2)

        # Combine heads, where self.d_out = self.num_heads * self.head_dim
        # 合并多头并做一次线性变换：(b, num_tokens, num_heads, head_dim) -> (b, num_tokens, d_out)
        context_vec = context_vec.contiguous().view(b, num_tokens, self.d_out)
        context_vec = self.out_proj(context_vec)  # optional projection

        return context_vec # MultiHead(Q, K, V)

    ####################################################
    # NEW
    def reset_cache(self):
        self.cache_k, self.cache_v = None, None
        self.ptr_current_pos = 0
    ####################################################


#####################################
# Chapter 4
#####################################
class LayerNorm(nn.Module):
    # Layer Normalization 数学公式：LN(x_i) = scale * [(x_i - mean) / (var^2 + eps)^(0.5)] + shift
    # x_i：输入向量的第 i 个元素
    # mean：均值
    # eps：小常熟，防止除零
    # scale：可学习的缩放参数
    # shift：可学习的偏移参数
    def __init__(self, emb_dim):
        super().__init__()
        self.eps = 1e-5
        self.scale = nn.Parameter(torch.ones(emb_dim)) # Shape torch.Size([emb_dim])
        self.shift = nn.Parameter(torch.zeros(emb_dim)) # Shape torch.Size([emb_dim])

    def forward(self, x): # Shape [batch_size, seq_len, emb_dim]
        mean = x.mean(dim=-1, keepdim=True) # 计算最后一列的均值，Shape [batch_size, seq_len, 1]
        var = x.var(dim=-1, keepdim=True, unbiased=False) # 计算最后一列的方差，Shape [batch_size, seq_len, 1]
        norm_x = (x - mean) / torch.sqrt(var + self.eps) # 标准化：减去均值，除以标准差，Shape [batch_size, seq_len, emb_dim]
        return self.scale * norm_x + self.shift # 缩放和平移，即 LN(x_i)，Shape [batch_size, seq_len, emb_dim]


class GELU(nn.Module):
    def __init__(self):
        super().__init__()

    def forward(self, x):
        return 0.5 * x * (1 + torch.tanh(
            torch.sqrt(torch.tensor(2.0 / torch.pi)) *
            (x + 0.044715 * torch.pow(x, 3))
        ))


class FeedForward(nn.Module):
    # Feed Forward Network 前馈网络
    # FFN(x) = GELU(x * W1 + b1) * W2 + b2，FFN 输入前后，Shape 保持不变
    def __init__(self, cfg):
        super().__init__()
        self.layers = nn.Sequential(
            nn.Linear(cfg["emb_dim"], 4 * cfg["emb_dim"]), # x * W1 + b1：执行升维线性变换
            GELU(), # 引入 GELU 激活函数，提供非线性变换，让模型能够学习复杂模式
            nn.Linear(4 * cfg["emb_dim"], cfg["emb_dim"]), # y * W2 + b2：执行降维线性变换
        ) # FFN 后输出与输入 x 具有相同的 Shape

    def forward(self, x):
        return self.layers(x)


class TransformerBlock(nn.Module):
    # 一个 TransformerBlock 块的串联模块有：Block(x)= x' + FFN( LN2(x' := x + Attention(LN1(x))) )
    #       x -> LayerNorm1 -> MultiHeadAttention -> Dropout -> x' -> LayerNorm2 -> FeedForward -> Dropout -> x''
    #         |                                                +↑  |                                 +↑
    #          --------------------------------------------------  ------------------------------------
    #
    # Pre-Norm (本代码)：训练更稳定、梯度流动更流畅、现代 Transformer 的标配
    # x = norm(x)
    # x = sublayer(x)
    # x = x + shortcut
    #
    # # 对比 Post-Norm (原始 Transformer)
    # x = sublayer(x)
    # x = norm(x + shortcut)
    def __init__(self, cfg):
        super().__init__()
        self.att = MultiHeadAttention(
            d_in=cfg["emb_dim"],
            d_out=cfg["emb_dim"],
            context_length=cfg["context_length"],
            num_heads=cfg["n_heads"],
            dropout=cfg["drop_rate"],
            qkv_bias=cfg["qkv_bias"])
        self.ff = FeedForward(cfg)
        self.norm1 = LayerNorm(cfg["emb_dim"])
        self.norm2 = LayerNorm(cfg["emb_dim"])
        self.drop_shortcut = nn.Dropout(cfg["drop_rate"])

    def forward(self, x, use_cache=False): # Shape [batch_size, num_tokens, emb_size]
        # Shortcut connection for attention block
        shortcut = x
        x = self.norm1(x)

        # x = self.att(x)   # Shape [batch_size, num_tokens, emb_size]
        ####################################################
        # NEW
        x = self.att(x, use_cache=use_cache)
        ####################################################

        x = self.drop_shortcut(x)
        x = x + shortcut  # Add the original input back

        # Shortcut connection for feed-forward block
        shortcut = x
        x = self.norm2(x)
        x = self.ff(x)
        x = self.drop_shortcut(x)
        x = x + shortcut  # Add the original input back

        return x


class GPTModel(nn.Module):
    def __init__(self, cfg):
        super().__init__()
        self.tok_emb = nn.Embedding(cfg["vocab_size"], cfg["emb_dim"])
        self.pos_emb = nn.Embedding(cfg["context_length"], cfg["emb_dim"])
        self.drop_emb = nn.Dropout(cfg["drop_rate"])

        # self.trf_blocks = nn.Sequential(
        #    *[TransformerBlock(cfg) for _ in range(cfg["n_layers"])]) # 大模型由多个块组成

        ####################################################
        # NEW
        # 改成 ModuleList 是为了在 forward 中传递额外参数（这里是 use_cache）给每个 TransformerBlock。
        #       forward 调用：for 循环单独处理每一个块，每个块可按需传入其它入参
        # Sequential 无法在传递数据的同时传递额外参数。
        #       forward 调用：x = sequential(x) # 自动串联多个块，只有输入，无法传入其它参数
        self.trf_blocks = nn.ModuleList(
            [TransformerBlock(cfg) for _ in range(cfg["n_layers"])])

        self.current_pos = 0
        ####################################################

        self.final_norm = LayerNorm(cfg["emb_dim"])
        self.out_head = nn.Linear(cfg["emb_dim"], cfg["vocab_size"], bias=False)

    # in_idx 的 Shape [batch_size, seq_len, emb_dim]
    #   使用 KVCache 时：非首次 forward 时 seq_len 为 1
    #   不使用 KVCache 时，每次 forward 时 seq_len 都加 1
    def forward(self, in_idx, use_cache=False):
        batch_size, seq_len = in_idx.shape # batch_size 个 token 长度为 seq_len(num_tokens) 的输入序列
        tok_embeds = self.tok_emb(in_idx) # Shape [batch_size, seq_len, emb_dim]

        # pos_embeds = self.pos_emb(torch.arange(seq_len, device=in_idx.device)) # Shape (seq_len, emb_dim)

        ####################################################
        # NEW
        if use_cache:
            # KVCache 下：首次推理时是 [0, seq_len]，后续增量推理时是 [self.current_pos, self.current_pos + 1]
            pos_ids = torch.arange(self.current_pos, self.current_pos + seq_len, device=in_idx.device, dtype=torch.long)
            self.current_pos += seq_len
        else:
            pos_ids = torch.arange(0, seq_len, device=in_idx.device, dtype=torch.long)
        pos_embeds = self.pos_emb(pos_ids).unsqueeze(0)
        ####################################################

        x = tok_embeds + pos_embeds # Shape [batch_size, seq_len, emb_dim]，pos_embeds 会自动广播到 [batch_size, seq_len, emb_dim]
        x = self.drop_emb(x) # Shape 保持不变

        # x = self.trf_blocks(x)
        ####################################################
        # NEW
        for blk in self.trf_blocks:
            x = blk(x, use_cache=use_cache) # 经过多个 TransformerBlock 块级联后的输出，Shape 保持不变
        ####################################################

        x = self.final_norm(x) # Shape [batch_size, seq_len, emb_dim] 保持不变
        logits = self.out_head(x) # Shape [batch_size, seq_len, vocab_size]
        return logits

    ####################################################
    # NEW
    def reset_kv_cache(self):
        for blk in self.trf_blocks:
            blk.att.reset_cache()
        self.current_pos = 0
    ####################################################


def generate_text_simple(model, idx, max_new_tokens, context_size):
    model.eval()
    # idx is (B, T) array of indices in the current context
    for _ in range(max_new_tokens):

        # Crop current context if it exceeds the supported context size
        # E.g., if LLM supports only 5 tokens, and the context size is 10
        # then only the last 5 tokens are used as context
        idx_cond = idx[:, -context_size:] # 取倒数第 context_size 列后的所有列

        # Get the predictions
        with torch.no_grad():
            logits = model(idx_cond)

        # Focus only on the last time step
        # (batch, n_token, vocab_size) becomes (batch, vocab_size)
        logits = logits[:, -1, :] # 获取最后一个 token 的预测，即当前序列的最后一个 token 对下一个 token 的得分预测列表

        # Get the idx of the vocab entry with the highest logits value
        # 选择概率最高的 token，作为模型对“下一个 token”的预测
        idx_next = torch.argmax(logits, dim=-1, keepdim=True)  # (batch, 1)

        # Append sampled index to the running sequence
        # 每循环一次，idx 的列数就会加一，下次循环喂入大模型的输入序列就变长一次，前面的序列又要重复计算一次 KV 值
        idx = torch.cat((idx, idx_next), dim=1)  # (batch, n_tokens + 1)

    return idx


####################################################
# NEW
def generate_text_simple_cached(model, idx, max_new_tokens,
                                context_size=None, use_cache=True):
    model.eval()
    ctx_len = context_size or model.pos_emb.num_embeddings # num_embeddings/embedding_dim 是 nn.Embedding 的属性

    with torch.no_grad():
        if use_cache:
            # Init cache with full prompt
            # 生成文本时，我们必须记住在两次单独的文本生成调用之间重置键和值缓冲区。
            # 否则，新提示的查询将关注前一个序列遗留的过时键，这会导致模型依赖不相关的上下文并产生不连贯的输出。
            model.reset_kv_cache()

            # 先传入包含多个 tokens 的初始序列，预测出下一个 token
            logits = model(idx[:, -ctx_len:], use_cache=True)

            # 后续预测时只传入包含一个 token 的 next_idx 到 model 中，
            # model 内利用 KVCache 来计算新 token 的 KV 值，缓存它并预测下一个 token
            for _ in range(max_new_tokens):
                # a) pick the token with the highest log-probability (greedy sampling)
                next_idx = logits[:, -1].argmax(dim=-1, keepdim=True)
                # b) append it to the running sequence
                idx = torch.cat([idx, next_idx], dim=1)
                # c) feed model only the new token
                logits = model(next_idx, use_cache=True)
        else:
            for _ in range(max_new_tokens):
                logits = model(idx[:, -ctx_len:], use_cache=False)
                next_idx = logits[:, -1].argmax(dim=-1, keepdim=True)
                idx = torch.cat([idx, next_idx], dim=1)

    return idx
####################################################


def main():
    GPT_CONFIG_124M = {
        "vocab_size": 50257,     # Vocabulary size
        "context_length": 1024,  # Context length，模型一次最多能处理多少个 token，模型能“记住”的上下文窗口大小
        "emb_dim": 768,          # Embedding dimension，每个词汇表里的 token 映射到 768 维向量
        "n_heads": 12,           # Number of attention heads
        "n_layers": 12,          # Number of layers
        "drop_rate": 0.1,        # Dropout rate
        "qkv_bias": False        # Query-Key-Value bias
    }

    torch.manual_seed(123)
    model = GPTModel(GPT_CONFIG_124M)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    model.to(device)
    model.eval()  # disable dropout

    start_context = "Hello, I am"

    tokenizer = tiktoken.get_encoding("gpt2")
    encoded = tokenizer.encode(start_context) # 文本在词汇表中的 IDs 列表
    encoded_tensor = torch.tensor(encoded, device=device).unsqueeze(0) # 将列表转换为张量，并在第 0 维增加一个纬度（batch 纬度）

    print(f"\n{50*'='}\n{22*' '}IN\n{50*'='}")
    print("\nInput text:", start_context) # Hello, I am
    print("Encoded input text:", encoded) # [15496, 11, 314, 716]
    print("encoded_tensor.shape:", encoded_tensor.shape) # torch.Size([1, 4])

    if torch.cuda.is_available():
        torch.cuda.synchronize()
    start = time.time()

    # token_ids = generate_text_simple(
    #     model=model,
    #     idx=encoded_tensor,
    #     max_new_tokens=200,
    #     context_size=GPT_CONFIG_124M["context_length"]
    # )

    ####################################################
    # NEW
    token_ids = generate_text_simple_cached(
        model=model,
        idx=encoded_tensor,
        max_new_tokens=200,
    )
    ####################################################

    if torch.cuda.is_available():
        torch.cuda.synchronize()
    total_time = time.time() - start

    decoded_text = tokenizer.decode(token_ids.squeeze(0).tolist())

    print(f"\n\n{50*'='}\n{22*' '}OUT\n{50*'='}")
    print("\nOutput:", token_ids) # tensor([[15496, 11, 314, 716, ..., 38136]])
    print("Output length:", len(token_ids[0])) # 204
    print("Output text:", decoded_text) # Hello, I am Featureiman Byeswickattribute argue ...

    print(f"\nTime: {total_time:.2f} sec") # 8.35 sec
    print(f"{int(len(token_ids[0])/total_time)} tokens/sec") # 24 tokens/sec
    if torch.cuda.is_available():
        max_mem_bytes = torch.cuda.max_memory_allocated()
        max_mem_gb = max_mem_bytes / (1024 ** 3)
        print(f"Max memory allocated: {max_mem_gb:.2f} GB")


if __name__ == "__main__":
    main()
