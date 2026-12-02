// The script watch's log rotation (dll_files.hpp, rotate_dll_file): a log beside the DLL that has reached its limit
// moves whole into one previous file, replacing it, and starts empty; below the limit, or missing, nothing happens.
// Runs on files beside this test, under test-only names, and removes them.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "dll_files.hpp"
#include "script_watch.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static const wchar_t* log_name = L"smt_rotation_test.log";
static const wchar_t* previous_name = L"smt_rotation_test.previous.log";

static std::string read(const wchar_t* name) {
    std::string text;
    return smt::read_dll_file(name, text, 1u << 20) ? text : std::string("<missing>");
}

int main() {
    smt::replace_dll_file(log_name, std::string());
    smt::replace_dll_file(previous_name, std::string());
    check(smt::script_log_limit == 5ull << 20, "the script log rotates at 5 MB");

    // Below the limit: nothing moves.
    smt::append_dll_file_line(log_name, "first line");
    check(!smt::rotate_dll_file(log_name, previous_name, 4096), "a log under its limit is left alone");
    check(read(log_name) == "first line\r\n" && read(previous_name).empty(), "nothing moved");

    // At the limit: the whole log moves to the previous file and the log starts empty.
    std::string expected = "first line\r\n";
    for (int i = 0; expected.size() < 4096; ++i) {
        const std::string line = "line " + std::to_string(i) + " of the first log";
        smt::append_dll_file_line(log_name, line.c_str());
        expected += line + "\r\n";
    }
    check(smt::rotate_dll_file(log_name, previous_name, 4096), "a log at its limit rotates");
    check(read(previous_name) == expected, "the previous file holds the whole log");
    check(read(log_name).empty(), "the log starts empty");
    check(!smt::rotate_dll_file(log_name, previous_name, 4096), "an empty log does not rotate again");

    // A second rotation replaces the previous file: one older file is kept.
    std::string second;
    for (int i = 0; second.size() < 5000; ++i) {
        const std::string line = "line " + std::to_string(i) + " of the second log";
        smt::append_dll_file_line(log_name, line.c_str());
        second += line + "\r\n";
    }
    check(smt::rotate_dll_file(log_name, previous_name, 4096), "the second log rotates");
    check(read(previous_name) == second, "only the latest previous file is kept");
    check(read(log_name).empty(), "the log starts empty again");
    smt::append_dll_file_line(log_name, "after");
    check(read(log_name) == "after\r\n", "appending continues after a rotation");

    // A missing log, or bad arguments: nothing happens.
    check(!smt::rotate_dll_file(L"smt_rotation_test_missing.log", previous_name, 16), "a missing log does not rotate");
    check(!smt::rotate_dll_file(log_name, previous_name, 0), "a zero limit is refused");

    // Clean up: empty the two files (the product has no delete call).
    smt::replace_dll_file(log_name, std::string());
    smt::replace_dll_file(previous_name, std::string());
    std::printf("log rotation: a log at its limit moves whole to one previous file and starts empty; under the limit, empty, "
                "missing or a zero limit: nothing moves; the script log's limit is 5 MB\n");
    return 0;
}
