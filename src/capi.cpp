#include "capi.h"

#include <cstddef>
#include <fstream>
#include <string>
#include <vector>

#include "kpp/lexer.hpp"
#include "kpp/token.hpp"

struct Kilate
{
    kpp::file_info fileInfo;
};

Kilate *kppInit(const char *filename, const char *sourceCode)
{
    if (!sourceCode)
        return nullptr;

    kpp::file_info fi{filename, sourceCode};
    return new Kilate{fi};
}

Kilate *kppInitWithFilename(const char *filename)
{
    std::ifstream f{filename};
    if (!f.is_open())
        return nullptr;

    std::string line, content;
    while (std::getline(f, line))
        content.append(line + '\n');

    f.close();
    return kppInit(filename, content.c_str());
}

void kppLex(Kilate *self)
{
    kpp::lexer l{self->fileInfo};
    self->fileInfo = l.tokenize();
}

KTokenVector kppGetTokens(Kilate *self)
{
    // as soon as self keeps alive as the handle, it's ok
    return reinterpret_cast<KToken>(&self->fileInfo.tokens);
}

template <typename T>
T *getAt(std::vector<T> &vec, std::size_t idx)
{

    if (idx >= vec.size())
        return nullptr;
    return &vec[idx];
}

KToken kppGetToken(KTokenVector tokensHandle, size_t idx)
{
    auto *tokens = reinterpret_cast<std::vector<kpp::token> *>(tokensHandle);
    auto *token = getAt(*tokens, idx);
    if (!token)
        return 0;
    return reinterpret_cast<KToken>(token);
}

const char *kppGetTokenValue(KToken tokenHandle)
{
    auto *token = reinterpret_cast<kpp::token *>(tokenHandle);
    auto const &value = token->get_value();
    return value.c_str();
}

KTokenKind kppGetTokenKind(KToken tokenHandle)
{
    return static_cast<KTokenKind>(reinterpret_cast<kpp::token *>(tokenHandle)->get_kind());
}
