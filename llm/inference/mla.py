import torch
import torch.nn as nn


class MultiHeadLatentAttention(nn.Module):
    def __init__(self, input_dim, latent_dim, num_heads):
        super().__init__()
        assert latent_dim % num_heads == 0, "latent_dim must be divisible by num_heads"

        self.latent_proj = nn.Linear(input_dim, latent_dim)  # 映射到潜在空间
        self.attention = nn.MultiheadAttention(
            embed_dim=latent_dim, num_heads=num_heads, batch_first=True)
        self.output_proj = nn.Linear(latent_dim, input_dim)  # 映射回原始空间

    def forward(self, x):
        # 输入映射到潜在空间
        latent = self.latent_proj(x)
        print(f"latent.shape = {latent.shape}")
        # 在潜在空间中计算多头注意力
        attn_output, _ = self.attention(query=latent, key=latent, value=latent)
        print(f"attn_output.shape = {attn_output.shape}")
        # 映射回原始空间
        output = self.output_proj(attn_output)
        print(f"output.shape = {output.shape}")
        return output


# 示例输入
batch_size, seq_len, emb_dim, latent_dim = 32, 512, 4096, 256
x = torch.rand(batch_size, seq_len, emb_dim)
print(f"x.shape = {x.shape}")
mla = MultiHeadLatentAttention(
    input_dim=emb_dim, latent_dim=latent_dim, num_heads=8)
output = mla(x)
print(f"output.shape = {output.shape}")

# x.shape = torch.Size([32, 512, 4096])
# latent.shape = torch.Size([32, 512, 256])
# attn_output.shape = torch.Size([32, 512, 256])
# output.shape = torch.Size([32, 512, 4096])
# output.shape = torch.Size([32, 512, 4096])
