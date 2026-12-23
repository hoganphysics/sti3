#ifndef STI_ENGINE_PARSEWITHDRAWAL_H
#define STI_ENGINE_PARSEWITHDRAWAL_H

#include <stop_token>

namespace STI::Engine
{
// Keep the C++20 wait primitive private to stidevice. Network code also
// includes the engine and job declarations in an older language mode.
struct ParseWithdrawal
{
    std::stop_source source;
};
}

#endif
