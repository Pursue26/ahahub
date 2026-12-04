import math
from dataclasses import dataclass
from typing import Tuple, Optional, Literal

import torch
from torch import nn
import torch.nn.functional as F
import torch.distributed as dist

from kernel import act_quant, weight_dequant, fp8_gemm


world_size = 1
rank = 0
block_size = 128
gemm_impl: Literal["bf16", "fp8"] = "bf16"
attn_impl: Literal["naive", "absorb"] = "absorb"


@dataclass
class ModelArgs:
    max_batch_size: int = 8
    max_seq_len: int = 4096 * 4
    dtype: Literal["bf16", "fp8"] = "bf16"
    vocab_size: int = 102400
    dim: int = 2048
    inter_dim: int = 10944
    moe_inter_dim: int = 1408
    n_layers: int = 27
    n_dense_layers: int = 1
    n_heads: int = 16
    # moe
    n_routed_experts: int = 64
    n_shared_experts: int = 2
    n_activated_experts: int = 6
    n_expert_groups: int = 1
    n_limited_groups: int = 1
    score_func: Literal["softmax", "sigmoid"] = "softmax"
    route_scale: float = 1.
    # mla
    q_lora_rank: int = 0
    kv_lora_rank: int = 512
    qk_nope_head_dim: int = 128
    qk_rope_head_dim: int = 64
    v_head_dim: int = 128
    # yarn
    original_seq_len: int = 4096
    rope_theta: float = 10000.0
    rope_factor: float = 40
    beta_fast: int = 32
    beta_slow: int = 1
    mscale: float = 1.


# ParallelEmbedding 把词表按 world_size 切分到各 rank，每个 rank 只存自己那一段权重；
# 前向时把全局 token id 转成局部索引、对不属于自己的 token 做 mask 清零，
# 查表后通过 all_reduce 求和，聚合出完整正确的 embedding——用通信换显存，是张量并行中词表并行的标准实现。
class ParallelEmbedding(nn.Module):
    def __init__(self, vocab_size: int, dim: int):
        super().__init__()
        self.vocab_size = vocab_size
        self.dim = dim
        assert vocab_size % world_size == 0
        # 分布式并行时，每个 rank 负责的词表的起始~终止索引（不含）
        self.part_vocab_size = (vocab_size // world_size)
        self.vocab_start_idx = rank * self.part_vocab_size
        self.vocab_end_idx = self.vocab_start_idx + self.part_vocab_size
        # 每个 GPU 只存自己那一段词表，不初始化，权重由外部加载
        self.weight = nn.Parameter(torch.empty(self.part_vocab_size, self.dim))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        if world_size > 1:
            # 构造布尔掩码：x 中的值（token id）不在本 rank 范围内的将为 True
            mask = (x < self.vocab_start_idx) | (x >= self.vocab_end_idx)
            x = x - self.vocab_start_idx  # 因 weight 的实际存储方式原因，对 x 内的值都减去一个起始偏移
            x[mask] = 0  # 把不属于本 rank 的 token id 清零（对应 mask 中为 True 的位置）
        # 将输入序列转换为输入特征嵌入
        y = F.embedding(x, self.weight)  # y shape (batch, seq_len, emb_dim)
        if world_size > 1:
            y[mask] = 0  # 把不属于本 rank 的位置的 embedding 内容清零
            # 跨所有 rank 求和。因为每个 token 只属于一个 rank，负责它的 rank 贡献非零值，其他 rank 都是零。
            # 求和便可以把属于其它 rank 的 token 拿过来，在本 rank 上得到输入序列中所有 token 唯一正确的 embedding。
            dist.all_reduce(y)
        # 返回完整 embedding，形状 (batch, seq_len, emb_dim)，所有 rank 上结果一致（都是完整正确的 embedding）
        return y


# output: (batch, seqlen, out_features)
def linear(x: torch.Tensor, weight: torch.Tensor, bias: Optional[torch.Tensor] = None) -> torch.Tensor:
    if weight.element_size() > 1:  # bf16/fp16：普通线性
        return F.linear(x, weight, bias)  # x @ weight^T
    elif gemm_impl == "bf16":  # fp8 权重但用 bf16 算：先反量化
        weight = weight_dequant(weight, weight.scale)
        return F.linear(x, weight, bias)
    else:  # fp8 权重 + fp8 GEMM：真 FP8 计算
        x, scale = act_quant(x, block_size)
        y = fp8_gemm(x, scale, weight, weight.scale)
        if bias is not None:
            y += bias
        return y


# Linear 是一个支持 FP8 块量化的参数容器，用类属性 dtype 做全局精度开关；
# 构造时根据权重字节数决定是否创建量化 scale；前向不自己算，而是委托给模块级 linear()，
# 由它根据权重精度和 gemm_impl 选择"普通线性 / 反量化后线性 / 真 FP8 GEMM"三条路径之一。
class Linear(nn.Module):
    dtype = torch.bfloat16

    def __init__(self, in_features: int, out_features: int, bias: bool = False, dtype=None):
        super().__init__()
        self.in_features = in_features
        self.out_features = out_features
        self.weight = nn.Parameter(torch.empty(
            out_features, in_features, dtype=dtype or Linear.dtype))
        # FP8 量化
        if self.weight.element_size() == 1:  # 判断权重是否是 1 字节类型，即 FP8
            # 计算量化 scale 的尺寸。FP8 采用块量化：每 block_size 个元素共享一个 scale
            scale_out_features = (out_features + block_size - 1) // block_size
            scale_in_features = (in_features + block_size - 1) // block_size
            # 创建 scale 参数，形状 (scale_out, scale_in)，dtype 为 float32
            self.weight.scale = self.scale = nn.Parameter(torch.empty(
                scale_out_features, scale_in_features, dtype=torch.float32))
        else:
            # bf16 分支不需要 scale，显式注册为 None。用 register_parameter 而不是 self.scale = None，
            # 是为了让 nn.Module 知道"这个模块有名为 scale 的参数，只是值为 None"
            self.register_parameter("scale", None)
        if bias:
            self.bias = nn.Parameter(torch.empty(self.out_features))
        else:
            self.register_parameter("bias", None)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return linear(x, self.weight, self.bias)


# 按列切分，在 PyTorch 权重存储里对应第 0 维（out_features）切分——所以"列并行"切的是输出维度。
# 输入 X 在每个 rank 都完整持有，无需通信。
class ColumnParallelLinear(Linear):
    def __init__(self, in_features: int, out_features: int, bias: bool = False, dtype=None):
        assert out_features % world_size == 0
        self.part_out_features = out_features // world_size
        super().__init__(in_features, self.part_out_features, bias, dtype)

    # forward 没有真正重写，还是父类的逻辑，
    # 也没有 all_reduce，这是列并行的特点——在后续的行并行一并 all_reduce 求和。
    def forward(self, x: torch.Tensor) -> torch.Tensor:
        y = linear(x, self.weight, self.bias)
        return y


# RowParallelLinear 通常和 ColumnParallelLinear 配对使用：
# 列并行切 W 的输出维度 → 行并行切 W 的输入维度和输入 X 的列 → 行并行一次 all_reduce
class RowParallelLinear(Linear):
    def __init__(self, in_features: int, out_features: int, bias: bool = False, dtype=None):
        assert in_features % world_size == 0
        self.part_in_features = in_features // world_size
        super().__init__(self.part_in_features, out_features, bias, dtype)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        y = linear(x, self.weight)
        if world_size > 1:
            dist.all_reduce(y)  # 行并行时做 all_reduce 求和
        # 先对"无 bias 的部分和"做 all_reduce，再统一加一次 bias
        # 如果每个 rank 都在 all_reduce 前加 bias，那么 n 个 rank 的 bias 会被求和成，结果错误
        if self.bias is not None:
            y += self.bias
        return y


# Root Mean Square Normalization，它是 LayerNorm 的简化版：
# 不做均值中心化，只除以均方根，且没有 bias。LLaMA、DeepSeek 等模型都用它，因为计算更省、效果相当。
class RMSNorm(nn.Module):
    def __init__(self, dim: int, eps: float = 1e-6):
        super().__init__()
        self.eps = eps
        self.weight = nn.Parameter(torch.ones(dim))  # 可学习的逐元素缩放参数

    def forward(self, x: torch.Tensor):
        x = x.float()  # 把输入转成 float32，平方后精度损失小，RMSNorm 后再转回原 dtype
        y = x * torch.rsqrt(x.pow(2).mean(-1, keepdim=True) + self.eps)
        return y.type_as(self.weight) * self.weight


def precompute_freqs_cis(args: ModelArgs) -> torch.Tensor:
    dim = args.qk_rope_head_dim
    seqlen = args.max_seq_len
    beta_fast = args.beta_fast
    beta_slow = args.beta_slow
    base = args.rope_theta
    factor = args.rope_factor

    def find_correction_dim(num_rotations, dim, base, max_seq_len):
        return dim * math.log(max_seq_len / (num_rotations * 2 * math.pi)) / (2 * math.log(base))

    def find_correction_range(low_rot, high_rot, dim, base, max_seq_len):
        low = math.floor(find_correction_dim(low_rot, dim, base, max_seq_len))
        high = math.ceil(find_correction_dim(high_rot, dim, base, max_seq_len))
        return max(low, 0), min(high, dim-1)

    def linear_ramp_factor(min, max, dim):
        if min == max:
            max += 0.001
        linear_func = (torch.arange(
            dim, dtype=torch.float32) - min) / (max - min)
        ramp_func = torch.clamp(linear_func, 0, 1)
        return ramp_func

    freqs = 1.0 / \
        (base ** (torch.arange(0, dim, 2, dtype=torch.float32) / dim))
    if seqlen > args.original_seq_len:
        low, high = find_correction_range(
            beta_fast, beta_slow, dim, base, args.original_seq_len)
        smooth = 1 - linear_ramp_factor(low, high, dim // 2)
        freqs = freqs / factor * (1 - smooth) + freqs * smooth

    t = torch.arange(seqlen)
    freqs = torch.outer(t, freqs)
    freqs_cis = torch.polar(torch.ones_like(freqs), freqs)
    return freqs_cis


def apply_rotary_emb(x: torch.Tensor, freqs_cis: torch.Tensor) -> torch.Tensor:
    dtype = x.dtype
    x = torch.view_as_complex(x.float().view(*x.shape[:-1], -1, 2))
    freqs_cis = freqs_cis.view(1, x.size(1), 1, x.size(-1))
    y = torch.view_as_real(x * freqs_cis).flatten(3)
    return y.to(dtype)


# MLA 实现多头潜在注意力，用低秩压缩把 KV 压到 512 维 latent、用解耦 RoPE 把位置部分（64 维）单独存，
# 默认的 absorb 模式通过权重吸收把解压矩阵 wkv_b 吸收进 Q 和输出，
# Cache 只存 latent + k_pe（576 维/token/层，与头数无关），
# 相比 naive 模式（存完整 K/V）显存降低一到两个数量级；
# 它支持 Q 可选压缩、YaRN 长上下文缩放、张量并行，是 DeepSeek-V2/V3 长上下文低成本推理的核心。
class MLA(nn.Module):
    def __init__(self, args: ModelArgs):
        super().__init__()
        self.dim = args.dim
        self.n_heads = args.n_heads
        self.n_local_heads = args.n_heads // world_size  # 本 rank 负责的头数（张量并行按头切分）
        self.q_lora_rank = args.q_lora_rank  # Q 也可以低秩压缩，但 Q 不进 Cache，主要省计算
        self.kv_lora_rank = args.kv_lora_rank  # 低秩 latent 向量维度，Cache 存储这个 KV
        self.qk_nope_head_dim = args.qk_nope_head_dim  # 每个头里不施加 RoPE 的维度
        self.qk_rope_head_dim = args.qk_rope_head_dim  # RoPE 分离，不参与压缩
        # Q/K 每头总维度。注意 Q/K 和 V 的 head_dim 不同：Q/K 是 192，V 是 128，这是 MLA 的特点（解耦 RoPE）。
        self.qk_head_dim = args.qk_nope_head_dim + args.qk_rope_head_dim
        self.v_head_dim = args.v_head_dim  # V 每头维度（128）
        self.softmax_scale = self.qk_head_dim ** -0.5  # 标准缩放：1/sqrt(192)

        # 默认方式，表示不压缩 Q，直接投影
        if self.q_lora_rank == 0:
            # 直接从 dim 投影到 n_heads × qk_head_dim，列并行（按头切分）
            self.wq = ColumnParallelLinear(
                self.dim, self.n_heads * self.qk_head_dim)
        else:  # 压缩 Q
            # 下投影到低秩，低秩后归一化（稳定低秩分解），上投影到多头 Q，列并行
            self.wq_a = Linear(self.dim, self.q_lora_rank)
            self.q_norm = RMSNorm(self.q_lora_rank)
            self.wq_b = ColumnParallelLinear(
                self.q_lora_rank, self.n_heads * self.qk_head_dim)

        # 下投影。一次投影出两部分：KV 的 latent 压缩，K 的 RoPE 不压缩部分
        self.wkv_a = Linear(self.dim, self.kv_lora_rank +
                            self.qk_rope_head_dim)
        self.kv_norm = RMSNorm(self.kv_lora_rank)  # latent 归一化
        # 上投影。从 latent 解压出 k_nope 和 v，每个头 128+128=256 维，列并行按头切分。
        self.wkv_b = ColumnParallelLinear(
            self.kv_lora_rank, self.n_heads * (self.qk_nope_head_dim + self.v_head_dim))
        # 输出投影。把多头 V 拼起来投影回 dim，行并行（输入按头切分，all_reduce 汇总）
        self.wo = RowParallelLinear(self.n_heads * self.v_head_dim, self.dim)

        # YaRN 修正
        if args.max_seq_len > args.original_seq_len:
            # YaRN 论文里的 attention scaling 修正公式，补偿长上下文下注意力分布的变化
            mscale = 0.1 * args.mscale * math.log(args.rope_factor) + 1.0
            # 乘 mscale² 是因为 Q 和 K 都被缩放，内积是平方关系
            self.softmax_scale = self.softmax_scale * mscale * mscale

        # 预分配 KV Cache buffer，两种模式显存差异巨大
        # 显存对比（以 n_heads=128 为例，V3 配置）：
        #     naive：128 × 320 = 40960 维/token/层；
        #     absorb：576 维/token/层。节省约 70 倍。
        if attn_impl == "naive":
            # naive 模式：存完整 k_cache (B, S, n_local_heads, qk_head_dim) 和
            # v_cache (B, S, n_local_heads, v_head_dim)。每 token 每头存 192+128=320 维。
            self.register_buffer("k_cache", torch.zeros(
                args.max_batch_size, args.max_seq_len, self.n_local_heads, self.qk_head_dim), persistent=False)
            self.register_buffer("v_cache", torch.zeros(
                args.max_batch_size, args.max_seq_len, self.n_local_heads, self.v_head_dim), persistent=False)
        else:
            # absorb 模式（默认）：只存 kv_cache (B, S, kv_lora_rank=512) 和
            # pe_cache (B, S, qk_rope_head_dim=64)。每 token 只存 512+64=576 维，【与头数无关】！
            self.register_buffer("kv_cache", torch.zeros(
                args.max_batch_size, args.max_seq_len, self.kv_lora_rank), persistent=False)  # False：推理临时缓存，不需要保存
            self.register_buffer("pe_cache", torch.zeros(
                args.max_batch_size, args.max_seq_len, self.qk_rope_head_dim), persistent=False)

    # 输入：x 形状 (B, seqlen, dim)，start_pos 是当前 token 在序列中的起始位置（KV Cache 已填充长度），
    # freqs_cis 是 RoPE 频率，mask 是因果掩码。
    def forward(self, x: torch.Tensor, start_pos: int, freqs_cis: torch.Tensor, mask: Optional[torch.Tensor]):
        bsz, seqlen, _ = x.size()
        end_pos = start_pos + seqlen

        # 计算 Q 矩阵
        if self.q_lora_rank == 0:  # 不压缩 Q
            q = self.wq(x)
        else:  # 压缩 Q
            q = self.wq_b(self.q_norm(self.wq_a(x)))
        # reshape 成 (B, S, n_local_heads, 192)，第 2 维是 n_local_heads 是正确的，
        # 因为 ColumnParallelLinear 对 out_features // world_size，即为 n_local_heads * qk_head_dim
        q = q.view(bsz, seqlen, self.n_local_heads, self.qk_head_dim)
        # 按最后一维拆成 q_nope（128）和 q_pe（64）：只有 q_pe 施加 RoPE，q_nope 不施加。
        # 这是 MLA 的解耦 RoPE——内容部分和位置部分分开处理。
        q_nope, q_pe = torch.split(
            q, [self.qk_nope_head_dim, self.qk_rope_head_dim], dim=-1)
        q_pe = apply_rotary_emb(q_pe, freqs_cis)

        # 计算 KV 矩阵
        kv = self.wkv_a(x)  # 一次投影出 (B, S, 512+64) 【这里也能看出，低秩压缩下与 n_heads 无关】
        kv, k_pe = torch.split(  # 拆成 kv（latent，512）和 k_pe（RoPE 部分，64）
            kv, [self.kv_lora_rank, self.qk_rope_head_dim], dim=-1)
        k_pe = apply_rotary_emb(k_pe.unsqueeze(2), freqs_cis)

        if attn_impl == "naive":
            q = torch.cat([q_nope, q_pe], dim=-1)  # 拼回完整 Q
            # 从 latent 解压出 k_nope 和 v，reshape 成 (B, S, n_local_heads, 256)
            kv = self.wkv_b(self.kv_norm(kv))
            kv = kv.view(bsz, seqlen, self.n_local_heads,
                         self.qk_nope_head_dim + self.v_head_dim)
            # 拆成 k_nope（128）和 v（128）
            k_nope, v = torch.split(
                kv, [self.qk_nope_head_dim, self.v_head_dim], dim=-1)
            # 拼成完整 K（192）。k_pe 每头共享同一个（expand 到头数），因为它不区分头。
            k = torch.cat(
                [k_nope, k_pe.expand(-1, -1, self.n_local_heads, -1)], dim=-1)
            # 写入 Cache：k_cache 和 v_cache 存完整 K/V
            self.k_cache[:bsz, start_pos:end_pos] = k
            self.v_cache[:bsz, start_pos:end_pos] = v
            # scores = q @ k_cache^T * scale：标准注意力打分。
            scores = torch.einsum(
                "bshd,bthd->bsht", q, self.k_cache[:bsz, :end_pos]) * self.softmax_scale
        else:
            wkv_b = self.wkv_b.weight if self.wkv_b.scale is None else weight_dequant(
                self.wkv_b.weight, self.wkv_b.scale, block_size)
            # （没有self.）wkv_b 形状 (n_heads × 256, kv_lora_rank)，reshape 成 (n_local_heads, -1, kv_lora_rank)
            wkv_b = wkv_b.view(self.n_local_heads, -1, self.kv_lora_rank)
            # 吸收 k_nope 的解压矩阵到 Q
            '''
            # 换种写法，便于理解
            W = wkv_b[:, :self.qk_nope_head_dim]  # (h, d, c)
            # q_nope: (b, s, h, d) -> (b, s, h, 1, d)
            q = q_nope.unsqueeze(-2)
            # W: (h, d, c) -> (1, 1, h, d, c)  广播到 (b, s, h, d, c)
            W_1 = W.unsqueeze(0).unsqueeze(0)
            # matmul 对最后两维做矩阵乘：(..., 1, d) @ (..., d, c) -> (..., 1, c)
            out = torch.matmul(q, W_1)  # (b, s, h, 1, c)
            # 去掉多余的那一维
            q_nope = out.squeeze(-2)  # (b, s, h, c)
            '''
            q_nope = torch.einsum("bshd,hdc->bshc", q_nope,
                                  wkv_b[:, :self.qk_nope_head_dim])
            # 写入 Cache：存 latent (512) 和 k_pe (64)
            self.kv_cache[:bsz, start_pos:end_pos] = self.kv_norm(kv)
            self.pe_cache[:bsz, start_pos:end_pos] = k_pe.squeeze(2)
            # 算注意力分数（两部分相加）：scores = (q_nope @ kv_cache^T + q_pe @ pe_cache^T) * scale
            scores = (torch.einsum("bshc,btc->bsht", q_nope, self.kv_cache[:bsz, :end_pos]) +
                      torch.einsum("bshr,btr->bsht", q_pe, self.pe_cache[:bsz, :end_pos])) * self.softmax_scale

        # 加因果掩码并 softmax
        if mask is not None:
            scores += mask.unsqueeze(1)
        scores = scores.softmax(dim=-1, dtype=torch.float32).type_as(x)

        # 加权求和 V
        if attn_impl == "naive":  # 直接用完整 V cache
            x = torch.einsum("bsht,bthd->bshd", scores,
                             self.v_cache[:bsz, :end_pos])
        else:
            # 在 latent 空间加权求和，得到 (B, S, n_heads, 512)
            x = torch.einsum("bsht,btc->bshc", scores,
                             self.kv_cache[:bsz, :end_pos])
            # 把 V 的解压矩阵吸收到输出
            x = torch.einsum("bshc,hdc->bshd", x, wkv_b[:, -self.v_head_dim:])
        x = self.wo(x.flatten(2))
        return x


# MLP 实现 SwiGLU 前馈网络 w2(SiLU(w1(x)) * w3(x))，采用"列并行 w1/w3 + 行并行 w2"的经典张量并行方案，
# w1/w3 各 rank 独立算输出切片、逐元素乘无通信，w2 算部分和后一次 all_reduce，整个 FFN 只通信一次；
# 它既用于 dense 层，也用于 MoE 的共享专家。
class MLP(nn.Module):
    def __init__(self, dim: int, inter_dim: int):  # 模型隐藏层维度、中间层维度
        super().__init__()
        self.w1 = ColumnParallelLinear(dim, inter_dim)  # W_up
        self.w2 = RowParallelLinear(inter_dim, dim)  # W_down
        self.w3 = ColumnParallelLinear(dim, inter_dim)  # W_gate

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return self.w2(F.silu(self.w1(x)) * self.w3(x))


# Gate 是 MoE 的门控网络，对每个 token 算专家打分（softmax 或 sigmoid），
# 可选地加 gate bias 和做分组路由（先选组再选专家），选出 top-k 专家并返回归一化后的路由权重；
# V3 的关键设计是 bias 只影响专家选择、不影响权重值（aux-loss-free 负载均衡），
# 以及 sigmoid + top-k 归一化 + route_scale 的稳定路由方案。
class Gate(nn.Module):
    def __init__(self, args: ModelArgs):
        super().__init__()
        self.dim = args.dim
        self.topk = args.n_activated_experts
        self.n_groups = args.n_expert_groups
        self.topk_groups = args.n_limited_groups
        self.score_func = args.score_func
        self.route_scale = args.route_scale
        self.weight = nn.Parameter(  # 每个专家一行，与 token 向量做内积得到打分
            torch.empty(args.n_routed_experts, args.dim))
        # 只在 dim == 7168 时启用（7168 是 DeepSeek-V3 的隐藏维度）。
        # 这是 V3 的 aux-loss-free 负载均衡机制：通过给每个专家加一个可学习的 bias 来调节路由倾向，
        # 避免某些专家过载/闲置，而不用额外的 aux loss。小模型（dim=2048）不启用，所以为 None。
        self.bias = nn.Parameter(torch.empty(
            args.n_routed_experts)) if self.dim == 7168 else None

    def forward(self, x: torch.Tensor) -> Tuple[torch.Tensor, torch.Tensor]:
        scores = linear(x, self.weight)  # x shape (token_count, dim)
        if self.score_func == "softmax":
            scores = scores.softmax(dim=-1, dtype=torch.float32)
        else:
            scores = scores.sigmoid()  # V3 用 sigmoid
        original_scores = scores  # 算权重用
        if self.bias is not None:
            scores = scores + self.bias  # 选专家用
        if self.n_groups > 1:
            # 把专家维重排成 (N, n_groups, experts_per_group)，便于按组聚合。
            scores = scores.view(x.size(0), self.n_groups, -1)
            if self.bias is None:
                # 无 bias 时，组分数 = 组内最大专家分数（amax 沿组内专家维）
                group_scores = scores.amax(dim=-1)
            else:
                # 有 bias 时，组分数 = 组内前 2 大分数之和（V3 的做法，比单取 max 更鲁棒）。形状 (N, n_groups)
                # [0] 对应 top2_vals, [1] 对应 top2_idx
                group_scores = scores.topk(2, dim=-1)[0].sum(dim=-1)
            # 选出分数最高的 topk_groups 个组，返回组索引，形状 (N, topk_groups)
            indices = group_scores.topk(self.topk_groups, dim=-1)[1]
            # 构造组掩码：形状 (N, n_groups)
            mask = torch.zeros_like(scores[..., 0]).scatter_(1, indices, True)
            scores = (scores * mask.unsqueeze(-1)).flatten(1)
        indices = torch.topk(scores, self.topk, dim=-1)[1]
        weights = original_scores.gather(1, indices)
        if self.score_func == "sigmoid":
            weights /= weights.sum(dim=-1, keepdim=True)
        weights *= self.route_scale
        return weights.type_as(x), indices


class Expert(nn.Module):
    def __init__(self, dim: int, inter_dim: int):
        super().__init__()
        self.w1 = Linear(dim, inter_dim)
        self.w2 = Linear(inter_dim, dim)
        self.w3 = Linear(dim, inter_dim)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return self.w2(F.silu(self.w1(x)) * self.w3(x))


# MoE 实现 V3 的混合专家层，采用专家并行（每个 rank 只持有 n_routed_experts/world_size 个路由专家）
# + 共享专家（每个 rank 完整副本，所有 token 都过）；
# 前向先用 Gate 路由，用 bincount 跳过空专家，用 torch.where 精确取出选中某专家的 token 并加权累加，
# 最后 all_reduce 汇总跨 rank 的专家贡献，再加上共享专家输出——用专家切分换显存，用一次 all_reduce 换正确性。
class MoE(nn.Module):
    def __init__(self, args: ModelArgs):
        super().__init__()
        self.dim = args.dim
        assert args.n_routed_experts % world_size == 0
        self.n_routed_experts = args.n_routed_experts
        self.n_local_experts = args.n_routed_experts // world_size
        self.n_activated_experts = args.n_activated_experts  # 每个 token 激活的专家数，即 top-k
        self.experts_start_idx = rank * self.n_local_experts
        self.experts_end_idx = self.experts_start_idx + self.n_local_experts
        # 门控网络，对每个 token 算专家打分、选 top-k、返回权重和索引。
        # 每个 rank 都有完整的 Gate（Gate 权重不切分，因为需要全局专家打分）。
        self.gate = Gate(args)
        # 专家列表，长度是全局专家数（64），但只有本 rank 负责的区间内是 Expert 实例，其余是 None
        # 每个 Expert 是 dim → moe_inter_dim → dim 的 SwiGLU FFN，moe_inter_dim=1408（这是"细粒度专家"——专家多但每个小）。
        self.experts = nn.ModuleList([Expert(args.dim, args.moe_inter_dim) if self.experts_start_idx <= i < self.experts_end_idx else None
                                      for i in range(self.n_routed_experts)])
        # 共享专家：n_shared_experts=2 个共享专家合并成一个 MLP，中间维度 2 × 1408 = 2816。
        # 共享专家每个 rank 都有完整副本，所有 token 都经过它，不参与路由。
        # 这是 DeepSeekMoE 的核心设计：共享专家捕捉通用知识，路由专家捕捉专有知识。
        self.shared_experts = MLP(
            args.dim, args.n_shared_experts * args.moe_inter_dim)

        # 注意：self.experts 是专家并行（按 rank 切），
        # self.shared_experts 是数据并行（每个 rank 完整副本），
        # self.gate 也是每个 rank 完整。

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        shape = x.size()  # (B, S, dim)
        # 展平成 (N, dim)，N = B×S，每个 token 一行。MoE 是逐 token 路由的。
        x = x.view(-1, self.dim)
        # 门控：weights 形状 (N, topk)（路由权重），indices 形状 (N, topk)（选中的全局专家 id）
        weights, indices = self.gate(x)
        # 输出累加器，形状 (N, dim)，初始全 0。每个 token 的 top-k 专家输出会加权累加到这里。
        y = torch.zeros_like(x)
        # 统计每个专家被选中的次数：用于跳过本 rank 没被选中的专家，避免空计算
        # indices.flatten()：(N×topk,) 的所有专家 id
        # bincount(..., minlength=64)：统计每个 id 出现次数，长度 64
        # .tolist()：转 Python 列表，便于下面 counts[i] == 0 判断
        counts = torch.bincount(
            indices.flatten(), minlength=self.n_routed_experts).tolist()
        # 每个 rank 只算自己的专家们
        for i in range(self.experts_start_idx, self.experts_end_idx):
            if counts[i] == 0:
                continue
            # 取出专家 i 的 SwiGLU FFN
            expert = self.experts[i]
            # 找出哪些 token 选中了专家 i（即哪些行有专家 i），以及是 top 几（即所在的列），
            # idx 和 top 都是一维张量
            idx, top = torch.where(indices == i)
            # 核心计算：
            #   x[idx]：取出选中专家 i 的 那些行，形状 (n_selected, dim)。
            #   expert(x[idx])：这些 token 过专家 FFN，输出 (n_selected, dim)。
            #   weights[idx, top, None]：取出对应权重，形状 (n_selected, 1)，None 是 unsqueeze(-1) 便于广播。
            #   *：按权重缩放
            #   y[idx] += ...：累加到输出。因为一个 token 可能选中多个专家，每个专家的贡献累加。
            y[idx] += expert(x[idx]) * weights[idx, top, None]
        # 共享专家：所有 token 都过共享 MLP，输出 (N, dim)。这是每个 rank 都完整计算的，不涉及路由。
        z = self.shared_experts(x)
        # 跨 rank 汇总路由专家输出。因为专家按 rank 切分，token 选中的专家可能在其他 rank 上，
        # 那个 rank 会算出贡献并累加到自己的 y；all_reduce 把所有 rank 的 y 求和，得到完整的路由专家输出。
        # 共享专家 z 不参与 all_reduce（每个 rank 都完整算了，再 reduce 会重复）。
        if world_size > 1:
            dist.all_reduce(y)
        # 路由专家输出 + 共享专家输出，reshape 回 (B, S, dim)。
        return (y + z).view(shape)


# 每个 Block 是"MLA 注意力 + (MLP 或 MoE)"。layer_id 传给 Block，
# 用于决定该层用 dense MLP 还是 MoE（layer_id < n_dense_layers 用 MLP，否则 MoE）。
class Block(nn.Module):
    def __init__(self, layer_id: int, args: ModelArgs):
        super().__init__()
        self.attn = MLA(args)
        self.ffn = MLP(
            args.dim, args.inter_dim) if layer_id < args.n_dense_layers else MoE(args)
        self.attn_norm = RMSNorm(args.dim)
        self.ffn_norm = RMSNorm(args.dim)

    def forward(self, x: torch.Tensor, start_pos: int, freqs_cis: torch.Tensor, mask: Optional[torch.Tensor]) -> torch.Tensor:
        x = x + self.attn(self.attn_norm(x), start_pos, freqs_cis, mask)
        x = x + self.ffn(self.ffn_norm(x))
        return x


# Transformer 是这份代码的顶层模型类，把 Embedding、N 层 Block、最终 RMSNorm、输出头串起来，
# 并负责分布式环境探测和权重精度设置。
class Transformer(nn.Module):
    def __init__(self, args: ModelArgs):
        # 探测分布式环境，决定张量并行的切分粒度，供所有并行层读取。
        # 单卡时自动退化为 world_size=1, rank=0
        global world_size, rank
        world_size = dist.get_world_size() if dist.is_initialized() else 1
        rank = dist.get_rank() if dist.is_initialized() else 0

        Linear.dtype = torch.float8_e4m3fn if args.dtype == "fp8" else torch.bfloat16
        super().__init__()

        # 全局变量和 Linear.dtype 必须在子层创建前就位，因为子层构造函数依赖它们

        self.max_seq_len = args.max_seq_len
        self.embed = ParallelEmbedding(args.vocab_size, args.dim)
        self.layers = torch.nn.ModuleList()
        for layer_id in range(args.n_layers):
            self.layers.append(Block(layer_id, args))
        # 在所有 Block 之后、输出头之前做归一化（Pre-Norm 架构的最后一步）
        self.norm = RMSNorm(args.dim)
        # 输出头：dim → vocab_size，列并行，每个 rank 算一部分词表的 logits。
        # 显式指定为默认 dtype（bf16），不用 Linear.dtype
        self.head = ColumnParallelLinear(
            args.dim, args.vocab_size, dtype=torch.get_default_dtype())
        # 预计算 RoPE 频率并注册为 buffer
        self.register_buffer(
            "freqs_cis", precompute_freqs_cis(args), persistent=False)

    @torch.inference_mode()  # 推理模式装饰器，只做推理、不支持训练
    def forward(self, tokens: torch.Tensor, start_pos: int = 0):
        # 本步处理的 token 数。预填充时 seqlen > 1，解码时 seqlen = 1
        seqlen = tokens.size(1)  # (B, seqlen) (序列中是 token ids)
        # 词表并行 embedding，输出 (B, seqlen, dim)
        h = self.embed(tokens)
        # 按位置切片 RoPE 频率：只取当前 token 对应的位置编码。
        # 预填充 start_pos=0 取前 seqlen 个，解码 start_pos=t, seqlen=1 取第 t 个。
        freqs_cis = self.freqs_cis[start_pos:start_pos+seqlen]
        mask = None
        # 构造因果掩码，只在 seqlen > 1（预填充）时需要，
        # 解码时 seqlen=1，不需要 mask（单 token 能看到所有历史）
        if seqlen > 1:
            # .triu_(1)：上三角（不含对角线）保留 -inf，其余置 0。
            # 即位置 i 只能看到 j <= i，j > i 被 mask 成 -inf（softmax 后为 0）。
            mask = torch.full((seqlen, seqlen), float(
                "-inf"), device=tokens.device).triu_(1)
        # 逐层前向：每层做 x = x + MLA(RMSNorm(x))，再 x = x + FFN(RMSNorm(x))。
        # start_pos 和 freqs_cis 传下去用于写 KV Cache 和施加 RoPE，mask 用于因果注意力。
        for layer in self.layers:
            h = layer(h, start_pos, freqs_cis, mask)
        # 最终归一化后只取最后一个 token 的隐藏状态：(B, seqlen, dim) → (B, dim)。
        # 因为这是自回归生成，只需要预测下一个 token。
        h = self.norm(h)[:, -1]
        # 输出头投影：(B, dim) → (B, vocab_size/world_size)，每个 rank 只算自己那部分词表的 logits（列并行）。
        logits = self.head(h)
        # 多卡时聚合词表 logits
        if world_size > 1:
            # 准备 world_size 个空张量，收集所有 rank 的 logits 切片，沿词表维拼接，得到完整 (B, vocab_size)
            all_logits = [torch.empty_like(logits) for _ in range(world_size)]
            dist.all_gather(all_logits, logits)
            logits = torch.cat(all_logits, dim=-1)
        # 返回 (B, vocab_size) 的 logits，所有 rank 上一致。
        return logits


if __name__ == "__main__":
    torch.set_default_dtype(torch.bfloat16)
    torch.set_default_device("cpu")
    torch.manual_seed(0)
    args = ModelArgs()
    # 生成一个形状为 (batch size=2, seq_len=128) 的 int64 张量，每个元素是从 [0, 102400) 区间内均匀随机采样的整数
    x = torch.randint(0, args.vocab_size, (2, 128))
    model = Transformer(args)
    print(model(x).size())  # torch.Size([2, 102400])
