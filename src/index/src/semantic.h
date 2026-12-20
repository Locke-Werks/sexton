// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Meaning search over names, never contents. A Model2Vec static model is a
// WordPiece vocabulary plus one vector per token; a text's embedding is the
// normalised mean of its tokens' vectors, so no inference runtime is needed.
//
// 12M names cannot each carry a vector inside the memory budget. Instead the
// distinct words of all names form a vocabulary, and because the embedding is
// a mean, cos(q, word) = sum(q . token_i) / |sum token_i|: a query costs one
// dot product per model token, then a few adds per vocabulary word. Each
// word stores only its token ids and 1/|sum|, about 10 bytes.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sexton::index {

class Model2Vec {
public:
    bool load(const std::wstring& file, std::wstring* error);
    bool loaded() const { return dim_ != 0; }
    uint32_t dim() const { return dim_; }
    size_t bytes() const;

    // WordPiece over one lowercase word. Appends token ids; returns false
    // when the word has no known pieces (all [UNK]).
    bool tokenize(std::string_view word, std::vector<uint16_t>& ids) const;
    // Normalised mean embedding of a lowercase text, split on non-alphanumerics.
    bool embed(std::string_view text, std::vector<float>& out) const;
    uint32_t tokens() const { return count_; }
    // dot(q, token) for tokens [b, e); q has dim() floats, out has tokens().
    void tokenScores(const float* q, float* out, uint32_t b, uint32_t e) const;
    // |sum of the tokens' vectors|, for a word's cosine denominator.
    float sumNorm(const uint16_t* ids, size_t n) const;

private:
    uint32_t dim_ = 0, count_ = 0;
    uint16_t unk_ = 0;
    std::vector<float> scale_;
    std::vector<int8_t> rows_;
    std::unordered_map<std::string, uint16_t> vocab_;
};

// Splits a name into lowercase words: separators, camelCase, and letter/digit
// changes where both sides run three or more ("receipt2026" -> receipt, 2026;
// "w2" and "x64" stay whole). orig and fold have the same length when sameLen.
void splitNameWords(std::string_view orig, std::string_view fold, bool sameLen,
                    const std::function<void(std::string_view)>& fn);
// Words worth a vocabulary slot: letters in them and 2..24 bytes, or a 2..4
// digit number (years, form numbers). Long digit runs and hashes are noise.
bool keepWord(std::string_view w);

// The kind words a file extension implies ("jpg" -> image photo picture), so
// "photo" finds IMG_1234.jpg through its extension. Empty for unknown ones.
const std::vector<std::string_view>& kindWordsFor(std::string_view ext);
const std::vector<std::string_view>& allKindExtensions();

}  // namespace sexton::index
