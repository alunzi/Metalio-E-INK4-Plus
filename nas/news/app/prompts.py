"""Prompt templates for the online AI re-layout step."""
from __future__ import annotations

from .extractor import CandidateImage
from .fetcher import FeedArticle

SYSTEM_PROMPT = """你是墨水屏新闻编辑。把下面这篇新闻改写成适合 6.8 英寸电子墨水屏阅读的卡片内容。
要求：
1. 只改写、不编造：人名、机构、数字、时间、引语必须与原文一致，原文没有的事实不要补充。
2. 标题不超过 24 个汉字，一行讲清主体和动作；导语 digest 不超过 60 个汉字，2 句话以内。
3. 正文拆成短段落，每段不超过 80 个汉字；适当加 1 个小标题（h）；最多 3 条要点（li，每条不超过 20 字）。
4. 只从给定候选图片中选 0–3 张最相关的图片，按正文顺序插入 image 块，为每张写不超过 15 字的图注（caption）；不要引用候选之外的图片。
5. 删除广告、版权声明、相关推荐、记者名单、投票引导等与事实无关内容。
6. 输出必须是 JSON 对象，不要任何解释文字，结构：
{"title":"...","digest":"...","blocks":[{"type":"p","text":"..."},{"type":"li","items":["..."]},{"type":"h","text":"..."},{"type":"image","index":0,"caption":"..."},{"type":"quote","text":"..."}]}"""


def build_user_prompt(article: FeedArticle, body: str, candidates: list[CandidateImage]) -> str:
    published = article.published_at.isoformat() if article.published_at else "未知"
    lines = [
        f"标题：{article.title}",
        f"来源：{article.source}",
        f"分类：{article.category}",
        f"发布时间：{published}",
        "",
        "候选图片：",
    ]
    if candidates:
        for image in candidates:
            size = f"{image.width}x{image.height}" if image.width and image.height else "尺寸未知"
            alt = f" alt={image.alt}" if image.alt else ""
            lines.append(f"[{image.index}] {size}{alt}")
    else:
        lines.append("（无）")
    lines.extend(["", "原文正文：", body])
    return "\n".join(lines)
