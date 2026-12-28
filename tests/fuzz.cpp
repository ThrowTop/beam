// Broken and hostile messages for shared folders, made up by libFuzzer: beam-fuzz -max_total_time=60
// It includes the source, to reach both sides without a network.

#include "../src/folders.cpp"
#include "../src/clip_image.h"
#include "../src/clips.h"
#include "../src/discovery.h"
#include "../src/invite.h"

using namespace beam;

namespace {

uv_loop_t loop;

void to_reader(std::span<const uint8_t> input) {
    const auto copy = std::make_shared<Copy>(&loop, nullptr, FolderSpec{false, {}, {}, L"C:\\beam-fuzz-none"}, [](const FolderState&) {}, Folders::Recycle{});
    copy->planning = true;  // Nothing on the disk.
    copy->broken = true;
    for (uint64_t size : {0, 3, 1000}) copy->asked.push_back({"A" + std::to_string(size), {"a" + std::to_string(size), {size, 1}}, L"C:\\beam-fuzz-none\\x.part", 0});
    // A length byte before every message.
    while (!input.empty()) {
        const size_t size = std::min<size_t>(input[0], input.size() - 1);
        const auto message = input.subspan(1, size);
        input = input.subspan(1 + size);
        if (message.empty()) continue;
        if (!copy->on_message(message)) break;
        // The two lists must always describe each other.
        if (copy->files.size() != copy->numbers.size()) std::abort();
        for (const auto& [number, key] : copy->numbers)
            if (copy->files.at(key).number != number || !safe_relative_path(copy->files.at(key).entry.name)) std::abort();
        for (const auto& one : copy->asked)
            if (one.offset > one.entry.info.size) std::abort();
        copy->planning = copy->broken = true;
    }
}

void to_owner(std::span<const uint8_t> input) {
    const auto mine = std::make_shared<Mine>(&loop, nullptr, FolderSpec{true, {}, {}, L"C:\\beam-fuzz-none"}, [](const FolderState&) {});
    mine->files["A"] = {1, {"a", {3, 1}}};
    mine->numbers[1] = "A";
    const auto link = std::make_shared<Mine::Link>();
    link->folder = mine;
    link->listed = true;
    while (!input.empty() && !link->ending) {
        const size_t size = std::min<size_t>(input[0], input.size() - 1);
        if (size) mine->on_message(*link, input.subspan(1, size));
        input = input.subspan(1 + size);
    }
}

// Both sides of a shared clipboard read the same messages.
void to_clipboard(std::span<const uint8_t> input) {
    Clips clips(&loop, nullptr, [](const Key&, Clip clip) { if (clip.bytes.empty() || clip.bytes.size() > kMaxClip) std::abort(); }, [](const Key&, ClipState) {});
    clips.set({Key{}});
    clips.send(std::make_shared<const Clip>(Clip{Clip::Kind::Text, {'a'}}));
    const uint8_t version = kClipVersion;
    Reader greeting({&version, 1});
    const auto link = clips.accept(nullptr, Key{}, greeting);
    while (!input.empty()) {
        const size_t size = std::min<size_t>(input[0], input.size() - 1);
        Clips::on_message(*link, input.subspan(1, size));
        input = input.subspan(1 + size);
    }
    Clips::closed(*link);
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
    uv_loop_init(&loop);
    return sodium_init() < 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const std::span<const uint8_t> input(data + 1, size - 1);
    switch (data[0] == 255 ? 5 : data[0] % 5) {  // What earlier runs found keeps its meaning.
        case 0: {
            // Past the greeting, which chance would rarely find.
            std::vector<uint8_t> all = {2, 1, 1};
            all.insert(all.end(), input.begin(), input.end());
            to_reader(all);
            break;
        }
        case 1: to_owner(input); break;
        case 5: {
            Reader reader(input);
            if (const auto peer = read_invited(reader); peer && !usable_name(peer->name)) std::abort();
            break;
        }
        case 3: to_clipboard(input); break;
        case 4:
            if (const auto image = clean_image(input); !image.empty() && clean_image(image) != image) std::abort();
            unpack_image(input);
            break;
        case 2:
            if (const auto code = folder_code({reinterpret_cast<const char*>(input.data()), input.size()}); code && folder_code(to_text(*code)) != code) std::abort();
            break;
    }
    return 0;
}
