#pragma once

#include <gtest/gtest.h>

#include "nio/io/executor.hpp"
#include "utils.hpp"

namespace io = nio::io;

struct Io : testing::Test
{
    io::executor e;
    jthread runner;

    void SetUp() override
    {
        runner = jthread([&]() { e.run(); });
    }

    void TearDown() override
    {
        e.stop();
        runner.join();
    }
};
