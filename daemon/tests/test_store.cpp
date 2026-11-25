#include "storage/transcription_store.h"
#include <cassert>
#include <cstdio>
#include <iostream>
#include <thread>
#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace saxon {

struct TempDatabase {
    std::string path;

    TempDatabase() {
        char buf[] = "/tmp/test_dictation_store_XXXXXX";
        int fd = mkstemp(buf);
        assert(fd >= 0);
        close(fd);
        path = buf;
    }

    ~TempDatabase() { std::remove(path.c_str()); }
};

void test_store_initialization() {
    TempDatabase db;
    TranscriptionStore store(db.path);

    bool init = store.initialize();
    assert(init);
}

void test_store_save_and_list() {
    TempDatabase db;
    TranscriptionStore store(db.path);
    store.initialize();

    TranscriptionEntry entry;
    entry.duration_ms = 1500;
    entry.model = "whisper-small";
    entry.language = "en";
    entry.text = "Hello world test";

    bool saved = store.saveTranscription(entry);
    assert(saved);

    auto history = store.listHistory(10);
    assert(history.size() == 1);
    assert(history[0].text == "Hello world test");
    assert(history[0].model == "whisper-small");
}

void test_store_search() {
    TempDatabase db;
    TranscriptionStore store(db.path);
    store.initialize();

    TranscriptionEntry e1;
    e1.text = "Meeting notes about project alpha";

    TranscriptionEntry e2;
    e2.text = "Grocery shopping list";

    store.saveTranscription(e1);
    store.saveTranscription(e2);

    auto results = store.searchHistory("project");
    assert(results.size() == 1);
    assert(results[0].text == "Meeting notes about project alpha");
}

void test_store_delete() {
    TempDatabase db;
    TranscriptionStore store(db.path);
    store.initialize();

    TranscriptionEntry entry;
    entry.text = "To be deleted";

    store.saveTranscription(entry);
    auto history = store.listHistory(10);
    assert(history.size() == 1);

    bool deleted = store.deleteTranscription(history[0].id);
    assert(deleted);

    auto after_delete = store.listHistory(10);
    assert(after_delete.empty());
}

void test_store_clear_history() {
    TempDatabase db;
    TranscriptionStore store(db.path);
    store.initialize();

    for (int i = 0; i < 5; ++i) {
        TranscriptionEntry entry;
        entry.text = "Entry " + std::to_string(i);
        store.saveTranscription(entry);
    }

    auto history = store.listHistory(10);
    assert(history.size() == 5);

    bool cleared = store.clearHistory();
    assert(cleared);

    auto after_clear = store.listHistory(10);
    assert(after_clear.empty());
}

void test_store_pagination() {
    TempDatabase db;
    TranscriptionStore store(db.path);
    store.initialize();

    for (int i = 0; i < 10; ++i) {
        TranscriptionEntry entry;
        entry.text = "Entry " + std::to_string(i);
        store.saveTranscription(entry);
    }

    auto page1 = store.listHistory(3, 0);
    assert(page1.size() == 3);

    auto page2 = store.listHistory(3, 3);
    assert(page2.size() == 3);
}

}

int main() {
    std::cout << "Running TranscriptionStore tests..." << std::endl;

    saxon::test_store_initialization();
    std::cout << "  initialization: PASS" << std::endl;

    saxon::test_store_save_and_list();
    std::cout << "  save and list: PASS" << std::endl;

    saxon::test_store_search();
    std::cout << "  search: PASS" << std::endl;

    saxon::test_store_delete();
    std::cout << "  delete: PASS" << std::endl;

    saxon::test_store_clear_history();
    std::cout << "  clear history: PASS" << std::endl;

    saxon::test_store_pagination();
    std::cout << "  pagination: PASS" << std::endl;

    std::cout << "All TranscriptionStore tests passed." << std::endl;
    return 0;
}
