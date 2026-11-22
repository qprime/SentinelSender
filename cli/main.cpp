#include <iostream>

#include "sentinel/cli/cli.hpp"

int main(int argc, char** argv) { return sentinel::cli::run(argc, argv, std::cout, std::cerr); }
