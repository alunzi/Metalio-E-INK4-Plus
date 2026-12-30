#pragma once

#include "reader_types.h"

#include <functional>
#include <string>

// On-device normalization of MOBI/AZW3/FB2 books into a private stored EPUB in
// the reading cache, consumed by the existing EPUB reader. The original book is
// never modified or replaced.

struct BookNormalizeResult {
    bool ok = false;
    bool unsupported = false;  // DRM/unknown encoding -> user-facing "不支持"
    std::string message;       // diagnostic text (not localized)
};

/** @brief 归一化进度回调，百分比 0..100 */
using BookNormalizeProgress = std::function<void(int percent)>;

/**
 * @brief 返回书籍可供阅读器打开的本地路径。
 * @param source_path 用户书籍原始路径（MOBI/AZW3/FB2 会命中阅读缓存中的归一化 EPUB）
 * @param format 源格式；EPUB/TXT/EBOOK 等无需转换的格式直接返回 source_path
 * @param progress 可选进度回调（仅真正转换时调用）
 */
std::string BookNormalizeResolvePath(const char* source_path, BookFormat format,
                                     const BookNormalizeProgress& progress, BookNormalizeResult* result);

/** @brief 仅查询已有归一化缓存，不触发转换；不存在返回空串 */
std::string BookNormalizeCachedEpubPath(const char* source_path, BookFormat format);
