// ============================================================================
// Music Playlist Manager (C++17) with Live miniaudio Playback (v12)
// ============================================================================
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <iostream>
#include <string>
#include <vector>
#include <deque>
#include <stack>
#include <unordered_map>
#include <map>
#include <memory>
#include <algorithm>
#include <cctype>
#include <random>
#include <functional>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>

namespace fs = std::filesystem;
using namespace std;

// ---------------------------------------------------------------- Global Audio State
static ma_engine g_engine;
static ma_sound g_currentSound;
static bool g_soundLoaded = false;
static bool g_audioInitialized = false;

class Playlist;
static Playlist* g_activePlaylist = nullptr; // playlist that auto-play follows
static recursive_mutex g_mutex;              // shared by the menu and auto-play thread

static void pauseConsole() {
    cout << "\n [Press Enter to return to menu...]";
    string dummy;
    getline(cin, dummy);
}

bool initAudioEngine() {
    if (ma_engine_init(NULL, &g_engine) == MA_SUCCESS) {
        g_audioInitialized = true;
        return true;
    }
    return false;
}

void stopAudio() {
    lock_guard<recursive_mutex> lock(g_mutex);
    if (g_soundLoaded) {
        ma_sound_stop(&g_currentSound);
        ma_sound_uninit(&g_currentSound);
        g_soundLoaded = false;
    }
}

// Returns true if the song actually started
bool playAudioFile(const string& filePath) {
    stopAudio();

    if (!g_audioInitialized) {
        cout << " [ERROR] Audio engine is not initialized!\n";
        return false;
    }

    ifstream checkFile(filePath);
    if (!checkFile.is_open()) {
        cout << " [ERROR] Cannot open file: \"" << filePath << "\"\n";
        cout << "         -> Make sure the file exists in your project folder!\n";
        return false;
    }
    checkFile.close();

    ma_result result = ma_sound_init_from_file(&g_engine, filePath.c_str(), 0, NULL, NULL, &g_currentSound);
    if (result != MA_SUCCESS) {
        cout << " [ERROR] miniaudio failed to decode: " << filePath << " (Error code: " << result << ")\n";
        return false;
    }

    g_soundLoaded = true;
    ma_sound_start(&g_currentSound);
    cout << " [PLAYING AUDIO] " << filePath << "\n";
    return true;
}

// Reads the real length of an audio file in seconds (0 if it cannot be determined)
static int probeDurationSeconds(const string& filePath) {
    ma_decoder dec;
    if (ma_decoder_init_file(filePath.c_str(), NULL, &dec) != MA_SUCCESS) return 0;
    ma_uint64 frames = 0;
    ma_decoder_get_length_in_pcm_frames(&dec, &frames);
    ma_uint32 rate = dec.outputSampleRate;
    ma_decoder_uninit(&dec);
    if (rate == 0 || frames == 0) return 0;
    return static_cast<int>((frames + rate - 1) / rate);
}

// ---------------------------------------------------------------- Online Fetcher (yt-dlp)
string fetchAudioTrack(const string& searchQuery) {
    if (!fs::exists("cache")) {
        fs::create_directory("cache");
    }

    // One file per song, so online songs do not overwrite each other
    string outputPath = "cache/track_" + to_string(hash<string>{}(searchQuery)) + ".mp3";

    if (fs::exists(outputPath) && fs::file_size(outputPath) > 0) {
        return outputPath; // already downloaded
    }

    cout << "\n [ONLINE FETCH] searching online for \"" << searchQuery << "\"...\n";
    cout << " please wait, this may take a while...\n";

    // SoundCloud first, then YouTube as fallback
    for (const string source : {"scsearch1:", "ytsearch1:"}) {
        string cmd = "yt-dlp \"" + source + searchQuery + "\" -x --audio-format mp3 -o \"" + outputPath + "\" --no-playlist --quiet";
        int res = system(cmd.c_str());

        if (res == 0 && fs::exists(outputPath) && fs::file_size(outputPath) > 0) {
            cout << " [SUCCESS] Audio downloaded to: " << outputPath << "\n";
            return outputPath;
        }
    }

    cout << " [ERROR] Failed to fetch online track.\n";
    return "";
}

// ---------------------------------------------------------------- Helpers
static string toLower(string s) {
    transform(s.begin(), s.end(), s.begin(),
              [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}

static string fmtDuration(int sec) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d:%02d", sec / 60, sec % 60);
    return string(buf);
}

static int parseDuration(const string& s) {
    try {
        size_t colon = s.find(':');
        if (colon == string::npos) {
            int v = stoi(s);
            return v > 0 ? v : -1;
        }
        int m = stoi(s.substr(0, colon));
        int sec = stoi(s.substr(colon + 1));
        if (m < 0 || sec < 0 || sec > 59 || (m == 0 && sec == 0)) return -1;
        return m * 60 + sec;
    } catch (...) {
        return -1;
    }
}

static string readLine(const string& prompt) {
    cout << prompt;
    string s;
    if (!getline(cin, s)) {
        cout << "\nInput closed. Exiting.\n";
        exit(0);
    }
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static int readInt(const string& prompt, int lo, int hi) {
    while (true) {
        string s = readLine(prompt);
        try {
            size_t pos;
            int v = stoi(s, &pos);
            if (pos == s.size() && v >= lo && v <= hi) return v;
        } catch (...) {}
        cout << " Please enter a number between " << lo << " and " << hi << ".\n";
    }
}

static bool allDigits(const string& s) {
    return !s.empty() && all_of(s.begin(), s.end(), [](unsigned char c) { return isdigit(c); });
}

// ---------------------------------------------------------------- Song
struct Song {
    string title;
    string artist;
    int duration = 0; // seconds
    string filePath;  // relative/absolute path to MP3/WAV file
};

static bool sameSong(const Song& a, const Song& b) {
    return toLower(a.title) == toLower(b.title) && toLower(a.artist) == toLower(b.artist);
}

static void printSong(const Song& s) {
    cout << "\"" << s.title << "\" by " << s.artist << " [" << fmtDuration(s.duration) << "]";
    if (!s.filePath.empty()) cout << " (File: " << s.filePath << ")";
}

// ------------------------------------------------------- Recently Played
class RecentlyPlayed {
    deque<Song> history_;
    static const size_t CAPACITY = 10;
public:
    void add(const Song& s) {
        lock_guard<recursive_mutex> lock(g_mutex); // auto-play thread and menu can both reach this
        for (auto it = history_.begin(); it != history_.end(); ++it) {
            if (sameSong(*it, s)) {
                history_.erase(it);
                break;
            }
        }
        history_.push_front(s);
        if (history_.size() > CAPACITY) history_.pop_back();
    }

    void display() const {
        lock_guard<recursive_mutex> lock(g_mutex);
        if (history_.empty()) {
            cout << " No songs played yet.\n";
            return;
        }
        const size_t cap = CAPACITY;
        cout << " Recently played (" << history_.size() << " of " << cap
             << ", most recent first):\n";
        int i = 1;
        for (const auto& s : history_) {
            cout << " " << i << ". ";
            printSong(s);
            if (i == 1) cout << "  <-- latest";
            cout << "\n";
            ++i;
        }
    }
};

// --------------------------------------------------------------- Merge Sort
using SongLess = function<bool(const Song&, const Song&)>;
static void mergeSort(vector<Song>& a, int l, int r, const SongLess& less) {
    if (l >= r) return;
    int m = l + (r - l) / 2;
    mergeSort(a, l, m, less);
    mergeSort(a, m + 1, r, less);
    vector<Song> tmp;
    tmp.reserve(r - l + 1);
    int i = l, j = m + 1;
    while (i <= m && j <= r) {
        if (less(a[j], a[i])) tmp.push_back(a[j++]);
        else tmp.push_back(a[i++]);
    }
    while (i <= m) tmp.push_back(a[i++]);
    while (j <= r) tmp.push_back(a[j++]);
    for (int k = 0; k < static_cast<int>(tmp.size()); ++k) a[l + k] = tmp[k];
}

// --------------------------------------------------------------- Playlist
enum class RepeatMode { Off, One, All };
enum class SortKey { Title, Artist, Duration };
using Lock = lock_guard<recursive_mutex>;

class Playlist {
    struct Node {
        Song song;
        Node* prev = nullptr;
        Node* next = nullptr;
        explicit Node(const Song& s) : song(s) {}
    };

    // One undo/redo entry: a full copy of the playlist plus a label of the action
    struct Snapshot {
        vector<Song> songs;
        string label;
    };
    static const size_t MAX_HISTORY = 50;

    string name_;
    Node* head_ = nullptr;
    Node* tail_ = nullptr;
    Node* current_ = nullptr;
    size_t size_ = 0;
    RepeatMode repeat_ = RepeatMode::All; // last song -> first song
    deque<Snapshot> undo_, redo_;
    RecentlyPlayed* recent_;
    mt19937 rng_{random_device{}()};

    void append(const Song& s) {
        Node* n = new Node(s);
        if (!tail_) head_ = tail_ = n;
        else {
            tail_->next = n;
            n->prev = tail_;
            tail_ = n;
        }
        ++size_;
    }

    void clear() {
        Node* n = head_;
        while (n) {
            Node* nx = n->next;
            delete n;
            n = nx;
        }
        head_ = tail_ = current_ = nullptr;
        size_ = 0;
    }

    vector<Song> toVector() const {
        vector<Song> v;
        v.reserve(size_);
        for (Node* n = head_; n; n = n->next) v.push_back(n->song);
        return v;
    }

    void rebuild(const vector<Song>& v) {
        bool had = current_ != nullptr;
        Song cur;
        if (had) cur = current_->song;
        clear();
        for (const auto& s : v) append(s);
        if (had) {
            for (Node* n = head_; n; n = n->next) {
                if (sameSong(n->song, cur)) {
                    current_ = n;
                    break;
                }
            }
            // The playing song no longer exists in the restored list: stop its audio
            if (!current_) stopAudio();
        }
    }

    void saveState(const string& label) {
        undo_.push_back({toVector(), label});
        if (undo_.size() > MAX_HISTORY) undo_.pop_front();
        redo_.clear();
    }

    // True only while this playlist's current song is actually loaded in the audio engine
    bool isPlaying() const { return g_soundLoaded && g_activePlaylist == this; }

    bool playNode(Node* n) {
        current_ = n;
        g_activePlaylist = this;

        stopAudio();
        cout << "\n Now playing: ";
        printSong(n->song);
        cout << "\n";

        bool started = false;
        if (!n->song.filePath.empty()) started = playAudioFile(n->song.filePath);
        else cout << " (No audio file attached to this song)\n";

        // Only songs that really started are added to the history
        if (started && recent_) recent_->add(n->song);
        return started;
    }

public:
    Playlist(string name, RecentlyPlayed* recent) : name_(move(name)), recent_(recent) {}
    ~Playlist() {
        Lock lock(g_mutex);
        if (g_activePlaylist == this) g_activePlaylist = nullptr;
        clear();
    }

    const string& name() const { return name_; }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    bool addSong(const Song& s) {
        Lock lock(g_mutex);
        for (Node* n = head_; n; n = n->next) {
            if (sameSong(n->song, s)) {
                cout << " That song is already in the playlist.\n";
                return false;
            }
        }
        saveState("Add song");
        append(s);
        cout << " Added: ";
        printSong(s);
        cout << "\n";
        return true;
    }

    bool removeSong(const string& key) {
        Lock lock(g_mutex);
        Node* target = nullptr;
        if (allDigits(key)) {
            size_t pos = strtoul(key.c_str(), nullptr, 10);
            if (pos >= 1 && pos <= size_) {
                target = head_;
                for (size_t i = 1; i < pos; ++i) target = target->next;
            }
        } else {
            string k = toLower(key);
            for (Node* n = head_; n; n = n->next) {
                if (toLower(n->song.title) == k) {
                    target = n;
                    break;
                }
            }
        }
        if (!target) {
            cout << " Song not found.\n";
            return false;
        }
        saveState("Remove song");
        Song removed = target->song;
        if (target->prev) target->prev->next = target->next;
        else head_ = target->next;
        if (target->next) target->next->prev = target->prev;
        else tail_ = target->prev;

        if (current_ == target) {
            stopAudio();
            current_ = nullptr; // nothing is playing now, so no stale "current" song
        }

        delete target;
        --size_;
        cout << " Removed: ";
        printSong(removed);
        cout << "\n";
        return true;
    }

    void play() {
        int count = 0;
        {
            Lock lock(g_mutex);
            if (empty()) {
                cout << " Playlist is empty. Please add songs first!\n";
                return;
            }
            // Display list of songs so the user can choose which one to play
            display();
            count = static_cast<int>(size_);
        }

        // Prompt WITHOUT holding the lock, so auto-play is not blocked while the user types
        int choice = readInt(" Enter song number to play (0 to cancel): ", 0, count);
        if (choice == 0) {
            cout << " Playback cancelled.\n";
            return;
        }

        Lock lock(g_mutex);
        if (choice > static_cast<int>(size_)) {
            cout << " Song not found.\n";
            return;
        }
        Node* target = head_;
        for (int i = 1; i < choice; ++i) {
            target = target->next;
        }

        playNode(target);
    }

    // Manual next: always moves forward, last song wraps to first
    void next() {
        Lock lock(g_mutex);
        if (empty()) {
            cout << " Playlist is empty.\n";
            return;
        }
        if (!current_) playNode(head_);
        else if (current_->next) playNode(current_->next);
        else if (repeat_ != RepeatMode::Off) playNode(head_);
        else {
            cout << " End of playlist reached.\n";
            stopAudio();
        }
    }

    void previous() {
        Lock lock(g_mutex);
        if (empty()) {
            cout << " Playlist is empty.\n";
            return;
        }

        Node* target = tail_;
        if (current_) {
            if (current_->prev) target = current_->prev;
            else if (repeat_ == RepeatMode::Off) {
                cout << " Already at the first song.\n";
                return;
            }
        }

        // Same song already loaded (one-song playlist): rewind, don't reload
        if (target == current_ && g_soundLoaded) {
            ma_sound_seek_to_pcm_frame(&g_currentSound, 0);
            ma_sound_start(&g_currentSound);
            cout << " Restarting: ";
            printSong(target->song);
            cout << "\n";
            return;
        }

        playNode(target);
    }

    // Called by the auto-play thread when a song finishes
    void autoAdvance() {
        Lock lock(g_mutex);
        if (!current_) { stopAudio(); return; }
        if (repeat_ == RepeatMode::One) { playNode(current_); return; }

        Node* n = current_;
        for (size_t tried = 0; tried < size_; ++tried) {
            n = n->next ? n->next : (repeat_ == RepeatMode::All ? head_ : nullptr);
            if (!n) break;
            if (playNode(n)) return; // songs that cannot play are skipped
        }

        cout << "\n Playback finished.\n";
        stopAudio();
    }

    void setRepeat(RepeatMode m) {
        repeat_ = m;
        if (g_soundLoaded) {
            ma_sound_set_looping(
                &g_currentSound,
                repeat_ == RepeatMode::One ? MA_TRUE : MA_FALSE
            );
        }
        cout << " Repeat mode: " << repeatName() << "\n";
    }

    string repeatName() const {
        switch (repeat_) {
            case RepeatMode::One: return "Repeat current song";
            case RepeatMode::All: return "Repeat entire playlist";
            default: return "Off";
        }
    }

    void shuffle() {
        Lock lock(g_mutex);
        if (size_ < 2) {
            cout << " Need at least 2 songs to shuffle.\n";
            return;
        }
        saveState("Shuffle");

        // Shuffle node pointers instead of copying songs
        vector<Node*> nodes;
        nodes.reserve(size_);
        for (Node* n = head_; n; n = n->next) nodes.push_back(n);

        for (size_t i = nodes.size() - 1; i > 0; --i) {
            uniform_int_distribution<size_t> d(0, i);
            swap(nodes[i], nodes[d(rng_)]);
        }

        // Relink the existing nodes in their new order
        for (size_t i = 0; i < nodes.size(); ++i) {
            nodes[i]->prev = i > 0 ? nodes[i - 1] : nullptr;
            nodes[i]->next = i + 1 < nodes.size() ? nodes[i + 1] : nullptr;
        }
        head_ = nodes.front();
        tail_ = nodes.back();
        cout << " Playlist shuffled.\n";
    }

    void search(const string& query, int searchType, bool exactDuration = false) const {
        Lock lock(g_mutex);
        string q = toLower(query);
        int found = 0, pos = 1, durationQuery = -1;

        if (searchType == 3 && exactDuration) {
            durationQuery = parseDuration(query);
            if (durationQuery <= 0) {
                cout << " Invalid duration format. Use m:ss or seconds.\n";
                return;
            }
        }

        for (Node* n = head_; n; n = n->next, ++pos) {
            bool match = false;
            if (searchType == 1) match = toLower(n->song.title).find(q) != string::npos;
            else if (searchType == 2) match = toLower(n->song.artist).find(q) != string::npos;
            else if (exactDuration) match = n->song.duration == durationQuery;
            else match = fmtDuration(n->song.duration).find(q) != string::npos;

            if (match) {
                cout << " " << pos << ". ";
                printSong(n->song);
                cout << "\n";
                ++found;
            }
        }
        if (!found) cout << " No matching songs.\n";
        else cout << " " << found << " match(es) found.\n";
    }

    void sortBy(SortKey key, bool ascending) {
        Lock lock(g_mutex);
        if (size_ < 2) {
            cout << " Need at least 2 songs to sort.\n";
            return;
        }
        saveState("Sort");
        vector<Song> v = toVector();
        SongLess less;
        switch (key) {
            case SortKey::Title:
                less = [](const Song& a, const Song& b) { return toLower(a.title) < toLower(b.title); };
                break;
            case SortKey::Artist:
                less = [](const Song& a, const Song& b) { return toLower(a.artist) < toLower(b.artist); };
                break;
            case SortKey::Duration:
                less = [](const Song& a, const Song& b) { return a.duration < b.duration; };
                break;
        }
        if (!ascending) {
            SongLess base = less;
            less = [base](const Song& a, const Song& b) { return base(b, a); };
        }
        mergeSort(v, 0, static_cast<int>(v.size()) - 1, less);
        rebuild(v);
        cout << " Playlist sorted.\n";
    }

    void undo() {
        Lock lock(g_mutex);
        if (undo_.empty()) {
            cout << " Nothing to undo.\n";
            return;
        }
        Snapshot snap = move(undo_.back());
        undo_.pop_back();
        redo_.push_back({toVector(), snap.label});
        if (redo_.size() > MAX_HISTORY) redo_.pop_front();
        rebuild(snap.songs);
        cout << " Undid: " << snap.label << "\n";
    }

    void redo() {
        Lock lock(g_mutex);
        if (redo_.empty()) {
            cout << " Nothing to redo.\n";
            return;
        }
        Snapshot snap = move(redo_.back());
        redo_.pop_back();
        undo_.push_back({toVector(), snap.label});
        if (undo_.size() > MAX_HISTORY) undo_.pop_front();
        rebuild(snap.songs);
        cout << " Redid: " << snap.label << "\n";
    }

    void display() const {
        Lock lock(g_mutex);
        int total = 0;
        for (Node* n = head_; n; n = n->next) total += n->song.duration;

        char totalBuf[64];
        if (total >= 3600)
            snprintf(totalBuf, sizeof(totalBuf), "%d:%02d:%02d", total / 3600, (total % 3600) / 60, total % 60);
        else
            snprintf(totalBuf, sizeof(totalBuf), "%d:%02d", total / 60, total % 60);

        cout << "\n Playlist: " << name_ << "\n";
        cout << " Songs: " << size_ << " Total duration: " << totalBuf
             << " Repeat: " << repeatName()
             << " Status: " << (isPlaying() ? "Playing" : "Stopped") << "\n";
        if (empty()) {
            cout << " (empty)\n";
            return;
        }
        cout << " ------------------------------------------------------------\n";
        int i = 1;
        for (Node* n = head_; n; n = n->next, ++i) {
            const string& path = n->song.filePath;
            error_code ec;
            const char* audioTag = path.empty() ? ""
                : fs::is_regular_file(fs::path(path), ec) ? " [Audio Attached]"
                : " [Audio Missing]";

            // [*] only marks a song that is actually playing
            bool marker = (n == current_ && isPlaying());
            cout << (marker ? " [*] " : "     ") << i << ". " << n->song.title << " | "
                 << n->song.artist << " | " << fmtDuration(n->song.duration) << audioTag << "\n";
        }
        cout << " ------------------------------------------------------------\n";
        cout << " [*] = currently playing song\n";
    }

    void showCurrent() const {
        Lock lock(g_mutex);
        if (!current_) {
            cout << " Play a song first (option 3).\n";
            return;
        }
        size_t position = 1;
        for (Node* n = head_; n && n != current_; n = n->next) ++position;

        // same wrap-around rule that next() / previous() use
        Node* prevNode = current_->prev ? current_->prev : (repeat_ != RepeatMode::Off ? tail_ : nullptr);
        Node* nextNode = current_->next ? current_->next : (repeat_ != RepeatMode::Off ? head_ : nullptr);

        const string& path = current_->song.filePath;
        error_code ec;
        string audioInfo = path.empty() ? "None"
            : path + (fs::is_regular_file(fs::path(path), ec) ? " (found)" : " (missing)");

        cout << " Current song:\n Position  : " << position << " of " << size_
             << "\n Title     : " << current_->song.title
             << "\n Artist    : " << current_->song.artist
             << "\n Duration  : " << fmtDuration(current_->song.duration)
             << "\n Audio File: " << audioInfo
             << "\n Status    : " << (isPlaying() ? "Playing" : "Stopped")
             << "\n Repeat    : " << repeatName()
             << "\n Previous  : " << (prevNode ? prevNode->song.title + (current_->prev ? "" : " (wraps around)") : string("None (first song)"))
             << "\n Next      : " << (nextNode ? nextNode->song.title + (current_->next ? "" : " (wraps around)") : string("None (last song)"))
             << "\n";
    }
};

// ---------------------------------------------------------------- Auto Play
class AutoPlayer {
    atomic<bool> running_{true};
    thread worker_;
public:
    AutoPlayer() : worker_([this] {
        while (running_) {
            this_thread::sleep_for(chrono::milliseconds(200));
            Lock lock(g_mutex);
            if (g_activePlaylist && g_soundLoaded && ma_sound_at_end(&g_currentSound)) {
                g_activePlaylist->autoAdvance();
                cout << " Enter choice: " << flush;
            }
        }
    }) {}

    void stop() {
        running_ = false;
        if (worker_.joinable()) worker_.join();
    }

    ~AutoPlayer() { stop(); }
};

static AutoPlayer g_autoPlayer;

// ---------------------------------------------------------------- Users
struct User {
    string username;
    size_t passHash;
    RecentlyPlayed recent;
    map<string, unique_ptr<Playlist>> playlists;
};

static size_t hashPassword(const string& pw) { return hash<string>{}("pl$alt::" + pw); }

class UserManager {
    unordered_map<string, unique_ptr<User>> users_;
public:
    bool isUsernameTaken(const string& name) const {
        return users_.count(toLower(name)) > 0;
    }

    bool registerUser(const string& name, const string& pw) {
        if (name.empty() || pw.empty()) {
            cout << " [ERROR] Username and password cannot be empty.\n";
            return false;
        }
        string key = toLower(name);
        if (users_.count(key)) {
            cout << " [ERROR] The username \"" << name << "\" is already taken. Please choose a different username!\n";
            return false;
        }
        auto u = make_unique<User>();
        u->username = name;
        u->passHash = hashPassword(pw);
        users_[key] = move(u);
        cout << " [SUCCESS] Registration successful! You can now log in.\n";
        return true;
    }

    User* login(const string& name, const string& pw) {
        auto it = users_.find(toLower(name));
        if (it == users_.end() || it->second->passHash != hashPassword(pw)) {
            cout << " Invalid username or password.\n";
            return nullptr;
        }
        cout << " Welcome, " << it->second->username << "!\n";
        return it->second.get();
    }
};

// ---------------------------------------------------------------- Menus
static void addSongFlow(Playlist& pl) {
    cout << "\n 1. add local song file\n";
    cout << " 2. search for song online\n";
    int choice = readInt(" Choice: ", 1, 2);

    Song s;
    if (choice == 1) {
        s.title = readLine(" Title: ");
        s.artist = readLine(" Artist: ");
        if (s.title.empty() || s.artist.empty()) {
            cout << " Title and artist cannot be empty.\n";
            return;
        }
        while (true) {
            s.duration = parseDuration(readLine(" Duration (m:ss or seconds): "));
            if (s.duration > 0) break;
            cout << " Invalid duration.\n";
        }
        s.filePath = readLine(" Audio File Path (e.g. track.mp3 or press Enter to skip): ");
        pl.addSong(s);
    } else {
        s.title = readLine(" Song title: ");
        s.artist = readLine(" Artist (or press Enter to skip): ");
        if (s.title.empty()) {
            cout << " Song title cannot be empty.\n";
            return;
        }
        string query = s.title;
        if (!s.artist.empty()) query += " " + s.artist;

        s.filePath = fetchAudioTrack(query);
        if (!s.filePath.empty()) {
            int real = probeDurationSeconds(s.filePath); // real length instead of a fake value
            s.duration = real > 0 ? real : 180;          // fallback only if it cannot be read
            pl.addSong(s);
        }
    }
}

static void playlistMenu(Playlist& pl) {
    while (true) {
        cout << "\n=== Playlist: " << pl.name() << " ===\n"
             << " 1. Add song                   2. Remove song\n"
             << " 3. Play / select song         4. Next song\n"
             << " 5. Previous song              6. Shuffle\n"
             << " 7. Set repeat mode            8. Search songs\n"
             << " 9. Sort songs                10. Undo\n"
             << "11. Redo                      12. Display playlist details\n"
             << "13. Song information          14. Stop Audio Playback\n"
             << " 0. Back\n";
        int choice = readInt("Choice: ", 0, 14);
        switch (choice) {
            case 1: addSongFlow(pl); pauseConsole(); break;
            case 2: {
                pl.display();
                string k = readLine(" Enter song number or exact title to remove: ");
                pl.removeSong(k);
                pauseConsole();
                break;
            }
            case 3: pl.play(); pauseConsole(); break;
            case 4: pl.next(); pauseConsole(); break;
            case 5: pl.previous(); pauseConsole(); break;
            case 6: pl.shuffle(); pauseConsole(); break;
            case 7: {
                cout << " 1. Off  2. Repeat current song  3. Repeat entire playlist\n";
                int c = readInt(" Choice: ", 1, 3);
                pl.setRepeat(c == 1 ? RepeatMode::Off : c == 2 ? RepeatMode::One : RepeatMode::All);
                pauseConsole();
                break;
            }
            case 8: {
                cout << " Search by:\n 1. Song Title\n 2. Artist Name\n 3. Duration\n";
                int type = readInt(" Choose search type: ", 1, 3);
                string q = readLine(" Enter search query: ");
                if (q.empty()) cout << " Empty search query.\n";
                else {
                    bool exact = false;
                    if (type == 3) {
                        cout << " 1. Exact duration\n 2. Partial duration\n";
                        exact = readInt(" Choose search mode: ", 1, 2) == 1;
                    }
                    pl.search(q, type, exact);
                }
                pauseConsole();
                break;
            }
            case 9: {
                cout << " Sort by: 1. Title  2. Artist  3. Duration\n";
                int k = readInt(" Choice: ", 1, 3);
                cout << " Order: 1. Ascending  2. Descending\n";
                int o = readInt(" Choice: ", 1, 2);
                pl.sortBy(k == 1 ? SortKey::Title : k == 2 ? SortKey::Artist : SortKey::Duration, o == 1);
                pauseConsole();
                break;
            }
            case 10: pl.undo(); pauseConsole(); break;
            case 11: pl.redo(); pauseConsole(); break;
            case 12: pl.display(); pauseConsole(); break;
            case 13: pl.showCurrent(); pauseConsole(); break;
            case 14: stopAudio(); cout << " Audio playback stopped.\n"; pauseConsole(); break;
            case 0: stopAudio(); return;
        }
    }
}

static void listPlaylists(const User& u) {
    if (u.playlists.empty()) {
        cout << " You have no playlists yet.\n";
        return;
    }
    int i = 1;
    for (const auto& kv : u.playlists)
        cout << " " << i++ << ". " << kv.second->name() << " (" << kv.second->size() << " songs)\n";
}

static void userMenu(User& u) {
    while (true) {
        cout << "\n=== " << u.username << "'s Library ===\n"
             << "1. Create playlist\n2. Open playlist\n3. Delete playlist\n"
             << "4. List playlists\n5. Recently played songs\n0. Logout\n";
        switch (readInt("Choice: ", 0, 5)) {
            case 1: {
                string n = readLine(" Playlist name: ");
                if (n.empty()) cout << " Name cannot be empty.\n";
                else if (u.playlists.count(n)) cout << " A playlist with that name exists.\n";
                else {
                    u.playlists[n] = make_unique<Playlist>(n, &u.recent);
                    cout << " Playlist created.\n";
                }
                break;
            }
            case 2: {
                listPlaylists(u);
                if (u.playlists.empty()) break;
                string n = readLine(" Enter playlist name: ");
                auto it = u.playlists.find(n);
                if (it == u.playlists.end()) cout << " Playlist not found.\n";
                else playlistMenu(*it->second);
                break;
            }
            case 3: {
                listPlaylists(u);
                if (u.playlists.empty()) break;
                string n = readLine(" Enter playlist name to delete: ");
                if (u.playlists.erase(n)) cout << " Playlist deleted.\n";
                else cout << " Playlist not found.\n";
                break;
            }
            case 4: listPlaylists(u); break;
            case 5: u.recent.display(); break;
            case 0: stopAudio(); cout << " Logged out.\n"; return;
        }
    }
}

int main() {
    if (initAudioEngine()) {
        cout << " [Audio Engine Initialized Successfully]\n";
    } else {
        cout << " [Warning: Failed to initialize Audio Engine]\n";
    }

    UserManager um;
    cout << "========================================\n"
         << "        MUSIC PLAYLIST MANAGER          \n"
         << "========================================\n";

    while (true) {
        cout << "\n1. Register\n2. Login\n0. Exit\n";
        switch (readInt("Choice: ", 0, 2)) {
            case 1: {
                string n;
                while (true) {
                    n = readLine(" Choose username: ");
                    if (n.empty()) cout << " [ERROR] Username cannot be empty. Please try again.\n";
                    else if (um.isUsernameTaken(n))
                        cout << " [ERROR] The username \"" << n << "\" is already taken. Please choose a different username!\n";
                    else break;
                }
                string p;
                while ((p = readLine(" Choose password: ")).empty())
                    cout << " [ERROR] Password cannot be empty. Please try again.\n";
                um.registerUser(n, p);
                break;
            }
            case 2: {
                string n = readLine(" Username: ");
                string p = readLine(" Password: ");
                if (User* u = um.login(n, p)) userMenu(*u);
                break;
            }
            case 0:
                g_autoPlayer.stop();
                stopAudio();
                if (g_audioInitialized) ma_engine_uninit(&g_engine);
                cout << "Goodbye!\n";
                return 0;
        }
    }
}
