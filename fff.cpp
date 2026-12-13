#define UNICODE
#define _UNICODE

#include <windows.h>
#include <shellapi.h>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <random>
#include <mutex>
#include <map>
#include <iostream>
#include "interception.h"

#pragma comment(lib, "interception.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winmm.lib") 
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

// --- СКАН-КОДЫ КЛАВИШ ---
#define SCAN_8    0x09
#define SCAN_HOME 0x47
#define SCAN_F11  0x57 
#define SCAN_F4   0x3E // F4 (0x3E / VK_F4)

struct ActiveKey {
    UINT scanCode;
    BYTE shift;
    std::chrono::high_resolution_clock::time_point releaseTime;
};

struct KeyLog {
    InterceptionKeyStroke stroke;
    double orig_time; 
    double new_time;  
};

// Глобальные контексты
InterceptionContext context;
InterceptionDevice keyboard_device = 0;
HWND hwndMain = NULL;
HWND hwndOverlay = NULL; 

std::wstring text_to_type = L"";
size_t current_index = 0;

// МЬЮТЕКСЫ И РАЗДЕЛЬНЫЕ ПУЛЫ ДЛЯ ОКОН
std::mutex data_mutex;
std::mutex overlay_mutex; 
std::vector<std::wstring> pool_field2;
std::vector<std::wstring> pool_field3;
std::vector<std::wstring> pool_field5;
std::vector<std::wstring> pool_augment;

std::wstring overlay_text = L""; 

size_t index_field2 = 0;
size_t index_field3 = 0;
size_t index_field5 = 0;

// ИСТОРИЯ ОТПРАВЛЕННЫХ ФРАЗ ДЛЯ ИСКЛЮЧЕНИЯ ПОВТОРОВ
std::vector<std::wstring> recent_sent_phrases;

std::mutex buffer_mutex;
std::vector<KeyLog> buffered_keys;

// АТОМАРНЫЕ ФЛАГИ АВТОТАЙПЕРА
std::atomic<bool> script_active(true); 
std::atomic<bool> autotyper_running(false); 
std::atomic<bool> stop_requested(false);     
std::atomic<bool> is_typing(false);
std::atomic<bool> is_playing_buffer(false);
std::atomic<bool> is_paused(false); 
std::atomic<bool> running(true);
std::atomic<bool> last_key_was_space(false); 

// Логика кастомной очереди фраз
std::atomic<int> current_turn(2);          
std::atomic<bool> send_field5_next(false); 

// ПАРАМЕТРЫ ХАОСА И ПРОЦЕНТОВ СВЯЗОК
std::atomic<double> MS_PER_CHAR(32.43);
std::atomic<int> cfg_typo_chance(35);
std::atomic<int> cfg_space_chance(25);  // Шанс сдвига пробела / разрыва слов (Тип 3)
std::atomic<int> cfg_sticky_chance(0);  // Залипание отключено
std::atomic<int> cfg_swap_chance(50);   // Перестановка букв (Тип 1)
std::atomic<int> cfg_miss_chance(50);   // Добавление соседнего символа (Тип 2)
std::atomic<int> cfg_swear_chance(20);
std::atomic<int> cfg_chaos_level(1);
std::atomic<int> cfg_augment_chance(50);

// Настраиваемые проценты взаимодействия Поля 5 и Поля 2
std::atomic<int> cfg_comb5_chance(8);     
std::atomic<int> cfg_follow5_chance(15);   

std::atomic<bool> cfg_auto_enter(true); 
std::atomic<bool> cfg_use_augment(true); 
std::atomic<bool> cfg_use_delay(true); 
std::atomic<bool> cfg_smart_split(true); 

// Параметры рандомного разделения по словам
std::atomic<bool> cfg_word_split_enabled(false);
std::atomic<int> cfg_word_split_min(2);
std::atomic<int> cfg_word_split_max(4);

std::atomic<int> cfg_delay_min(2000);
std::atomic<int> cfg_delay_max(4000);

// ХЭНДЛЫ GUI
HWND hEditField1, hEditField2, hEditField3, hEditField4, hEditField5, hEditAugment;
HWND hEditWPM, hEditTypo, hEditSpace, hEditSticky, hEditSwap, hEditMiss, hEditSwear, hEditChaos, hEditAugChance;
HWND hEditDelayMin, hEditDelayMax;
HWND hEditComb5, hEditFollow5; 
HWND hCheckAutoEnter, hCheckUseAugment, hCheckUseDelay, hCheckSmartSplit; 
HWND hCheckWordSplit;        
HWND hEditWordSplitMin;      
HWND hEditWordSplitMax;      
HWND hBtnLoad;

// ДИЗАЙН
HBRUSH hBkgBrush = NULL;  
HBRUSH hEditBrush = NULL; 
HFONT hFontGlobal = NULL; 

// --- ФУНКЦИИ ИСКЛЮЧЕНИЯ ПОВТОРОВ ---
bool IsRecentlySent(const std::wstring& line) {
    for (const auto& past : recent_sent_phrases) {
        if (past == line) return true;
    }
    return false;
}

void RecordSentPhrase(const std::wstring& line) {
    if (line.empty()) return;
    recent_sent_phrases.push_back(line);
    if (recent_sent_phrases.size() > 3) { 
        recent_sent_phrases.erase(recent_sent_phrases.begin());
    }
}

// --- ФУНКЦИЯ УМНОГО РАЗДЕЛЕНИЯ ФРАЗ С ПЕРЕНОСОМ (ENTER) ---
std::wstring SplitPhraseSmart(std::wstring text) {
    std::vector<std::wstring> core_anchors = {
        L"я твою мать ебал",
        L"я твою мать резал",
        L"я твою маму ебал",
        L"я твою маму резал",
        L"я твоего отца ебал"
    };

    std::vector<std::wstring> sub_tokens = {
        L"в жопу",
        L"каждый день",
        L"каждый раз",
        L"сидел"
    };

    for (const auto& anchor : core_anchors) {
        size_t pos = text.find(anchor);
        if (pos != std::wstring::npos) {
            size_t endPos = pos + anchor.length();
            if (endPos < text.length() && text[endPos] == L' ') {
                text[endPos] = L'\n';
            }
        }
    }

    for (const auto& token : sub_tokens) {
        size_t pos = 0;
        while ((pos = text.find(token, pos)) != std::wstring::npos) {
            if (pos > 0 && text[pos - 1] == L' ') {
                text[pos - 1] = L'\n';
            }
            pos += token.length();
        }
    }

    return text;
}

// --- РАНДОМНОЕ РАЗДЕЛЕНИЕ ПО КОЛИЧЕСТВУ СЛОВ ---
std::wstring SplitPhraseByWordCount(const std::wstring& text, int minWords, int maxWords) {
    if (minWords < 1) minWords = 1;
    if (maxWords < minWords) maxWords = minWords;

    std::vector<std::wstring> segments;
    std::wstring seg;
    for (wchar_t c : text) {
        if (c == L'\n') {
            segments.push_back(seg);
            seg.clear();
        } else {
            seg += c;
        }
    }
    segments.push_back(seg);

    std::wstring result;
    for (size_t si = 0; si < segments.size(); ++si) {
        const std::wstring& s = segments[si];

        std::vector<std::wstring> words;
        std::wstring w;
        for (wchar_t c : s) {
            if (c == L' ') {
                if (!w.empty()) { words.push_back(w); w.clear(); }
            } else {
                w += c;
            }
        }
        if (!w.empty()) words.push_back(w);

        int groupSize = minWords + (rand() % (maxWords - minWords + 1));
        int count = 0;
        for (size_t wi = 0; wi < words.size(); ++wi) {
            result += words[wi];
            count++;
            if (wi < words.size() - 1) {
                if (count >= groupSize) {
                    result += L'\n';
                    count = 0;
                    groupSize = minWords + (rand() % (maxWords - minWords + 1));
                } else {
                    result += L' ';
                }
            }
        }

        if (si < segments.size() - 1) result += L'\n';
    }
    return result;
}

// --- АНАЛОГ Neighbors ИЗ AHK СКРИПТА ---
std::wstring GetRussianNeighbors(wchar_t c) {
    switch (towlower(c)) {
        case L'й': return L"цф";     case L'ц': return L"йуфы";   case L'у': return L"цкыв";
        case L'к': return L"уева";   case L'е': return L"кнпа";   case L'н': return L"егпр";
        case L'г': return L"ншро";   case L'ш': return L"гщол";   case L'щ': return L"шзлд";
        case L'з': return L"щхдж";   case L'х': return L"зъжэ";   case L'ъ': return L"хэ";
        case L'ф': return L"йцыя";   case L'ы': return L"цуфвяч";  case L'в': return L"укыачс";
        case L'а': return L"кевпсм";  case L'п': return L"енарми"; 
        case L'р': return L"нгпоит";  case L'о': return L"гшрлтб";  case L'л': return L"шщодьб";
        case L'д': return L"щзлжбю";  case L'ж': return L"зхдэю";   case L'э': return L"хъж";
        case L'я': return L"фыч";     case L'ч': return L"ывяс";   case L'с': return L"вачм";
        case L'м': return L"апси";    case L'и': return L"прмт";   case L'т': return L"роиь";
        case L'ь': return L"олтб";    case L'б': return L"лдью";   case L'ю': return L"джб";
        default: return L"";
    }
}

bool IsFemalePhrase(const std::wstring& text) {
    std::vector<std::wstring> triggers = { L"ебаная", L"ебучая", L"ебливая", L"дура", L"шлюха", L"мать", L"шалава", L"подстилочка", L"сука", L"обезьяна" };
    std::wstring lower = text;
    for (auto& c : lower) c = towlower(c);
    for (const auto& t : triggers) {
        if (lower.find(t) != std::wstring::npos) return true;
    }
    return false;
}

// --- ИСПРАВЛЕННЫЙ И ТОЧНЫЙ ГЕНЕРАТОР ОШИБОК ---
std::wstring ApplyComplexErrors(std::wstring text) {
    int chaos = cfg_chaos_level.load();
    int typo_chance = cfg_typo_chance.load();
    int swap_chance = cfg_swap_chance.load();
    int miss_chance = cfg_miss_chance.load();
    int space_chance = cfg_space_chance.load();

    // Разбиваем строку на токены (слова, пробелы, переводы строк), чтобы безопасно управлять границами
    std::vector<std::wstring> tokens;
    std::wstring current = L"";
    for (wchar_t c : text) {
        if (c == L' ' || c == L'\n') {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
            tokens.push_back(std::wstring(1, c));
        } else {
            current += c;
        }
    }
    if (!current.empty()) tokens.push_back(current);

    // --- ТИП 3: Сдвиг символов на границе слов или разрыв слова (без вылетов в начало строки) ---
    if ((rand() % 100) < space_chance && tokens.size() >= 3) {
        std::vector<size_t> space_indices;
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i] == L" ") space_indices.push_back(i);
        }
        if (!space_indices.empty()) {
            size_t s_idx = space_indices[rand() % space_indices.size()];
            if (s_idx > 0 && s_idx + 1 < tokens.size() && 
                tokens[s_idx - 1] != L"\n" && tokens[s_idx + 1] != L"\n") {
                
                int action = rand() % 3;
                if (action == 0 && tokens[s_idx - 1].length() > 1) {
                    // Перенос последней буквы левого слова через пробел (например: "брал нахуй" -> "бра лнахуй")
                    wchar_t last_char = tokens[s_idx - 1].back();
                    tokens[s_idx - 1].pop_back();
                    tokens[s_idx + 1].insert(tokens[s_idx + 1].begin(), last_char);
                } 
                else if (action == 1 && tokens[s_idx + 1].length() > 1) {
                    // Перенос первой буквы правого слова перед пробелом (например: "брал нахуй" -> "бралн ахуй")
                    wchar_t first_char = tokens[s_idx + 1].front();
                    tokens[s_idx + 1].erase(tokens[s_idx + 1].begin());
                    tokens[s_idx - 1] += first_char;
                }
                else {
                    // Разрыв слова внутри с добавлением пробела или Enter (например: "реза\nлнахуй")
                    size_t target_tok = (rand() % 2 == 0 && s_idx > 0) ? s_idx - 1 : s_idx + 1;
                    if (tokens[target_tok].length() > 2) {
                        size_t split_pos = 1 + (rand() % (tokens[target_tok].length() - 1));
                        std::wstring part1 = tokens[target_tok].substr(0, split_pos);
                        std::wstring part2 = tokens[target_tok].substr(split_pos);
                        tokens[target_tok] = part1;
                        tokens.insert(tokens.begin() + target_tok + 1, part2);
                        tokens.insert(tokens.begin() + target_tok + 1, std::wstring(1, (rand() % 2 == 0 ? L' ' : L'\n')));
                    }
                }
            }
        }
    }

    int total_weight = swap_chance + miss_chance;
    if (total_weight <= 0) total_weight = 100;

    // --- ТИП 1 и ТИП 2 ОШИБКИ ВНУТРИ СЛОВ ---
    for (auto& tok : tokens) {
        if (tok == L" " || tok == L"\n") continue;
        std::wstring lower_tok = tok;
        for (auto& c : lower_tok) c = towlower(c);
        if (lower_tok == L"сын") continue;

        if (tok.length() >= 2 && (rand() % 100) < typo_chance) {
            for (int l = 0; l < chaos; ++l) {
                int roll = (rand() % total_weight) + 1;
                if (roll <= swap_chance) {
                    // ТИП 1: Перестановка соседних букв (миссы типа "нахйу", "наухй")
                    if (tok.length() > 1) {
                        size_t pos = rand() % (tok.length() - 1);
                        std::swap(tok[pos], tok[pos + 1]);
                    }
                } else {
                    // ТИП 2: Вставка соседней клавиши (ошибки типа "нгахуй", "нахъйу")
                    size_t pos = rand() % tok.length();
                    std::wstring nb = GetRussianNeighbors(tok[pos]);
                    if (!nb.empty()) {
                        wchar_t neighbor_char = nb[rand() % nb.length()];
                        tok.insert(pos + 1, 1, neighbor_char);
                    } else {
                        tok.insert(pos + 1, 1, tok[pos]);
                    }
                }
            }
        }
    }

    // Собираем токены обратно в итоговую строку
    std::wstring result = L"";
    for (const auto& tok : tokens) {
        result += tok;
    }
    
    while (!result.empty() && result.back() == L' ') result.pop_back();
    while (!result.empty() && result.front() == L' ') result.erase(result.begin());
    
    return result;
}

std::wstring ProcessAndSplitText(std::wstring raw_text) {
    std::wstring after_smart = cfg_smart_split.load() ? SplitPhraseSmart(raw_text) : raw_text;

    std::wstring after_word_split = after_smart;
    if (cfg_word_split_enabled.load()) {
        int wMin = cfg_word_split_min.load();
        int wMax = cfg_word_split_max.load();
        after_word_split = SplitPhraseByWordCount(after_smart, wMin, wMax);
    }

    std::vector<std::wstring> sub_lines;
    std::wstring temp;
    for (wchar_t c : after_word_split) {
        if (c == L'\n') {
            if (!temp.empty()) sub_lines.push_back(temp);
            temp.clear();
        } else {
            temp += c;
        }
    }
    if (!temp.empty()) sub_lines.push_back(temp);

    std::wstring result = L"";
    for (size_t i = 0; i < sub_lines.size(); ++i) {
        std::wstring line = sub_lines[i];
        
        while (!line.empty() && line.back() == L' ') line.pop_back();
        while (!line.empty() && line.front() == L' ') line.erase(line.begin());

        std::wstring processed = ApplyComplexErrors(line);
        result += processed;
        if (i < sub_lines.size() - 1) {
            result += L"\n";
        }
    }
    return result;
}

double get_time() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart / (double)f.QuadPart;
}

void PreciseSleep(double milliseconds) {
    if (milliseconds <= 0.0) return;
    LARGE_INTEGER t, f, current;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    double target = (double)t.QuadPart + (milliseconds / 1000.0) * (double)f.QuadPart;
    while (true) {
        QueryPerformanceCounter(&current);
        if ((double)current.QuadPart >= target) break;
        double remainingMs = ((target - (double)current.QuadPart) / (double)f.QuadPart) * 1000.0;
        if (remainingMs > 2.0) Sleep(1); else YieldProcessor();
    }
}

void PlayBufferedKeys() {
    std::vector<KeyLog> playQueue;
    {
        std::lock_guard<std::mutex> lock(buffer_mutex);
        playQueue = buffered_keys;
        buffered_keys.clear();
    }
    if (playQueue.empty() || keyboard_device == 0) return;
    is_playing_buffer = true;

    double speedMultiplier = 1.5; 
    std::vector<double> allNewDownTimes;
    std::map<unsigned short, std::vector<double>> keyNewDownTimes;
    double lastOrigDownTime = 0.0;
    double lastNewDownTime = 0.0;
    bool isFirstDown = true;

    for (auto& ev : playQueue) {
        bool isUp = (ev.stroke.state & INTERCEPTION_KEY_UP) != 0;
        if (!isUp) {
            double deltaOrig = isFirstDown ? 0.0 : (ev.orig_time - lastOrigDownTime);
            isFirstDown = false;
            double scaledDelta = deltaOrig / speedMultiplier;
            if (scaledDelta > 0.100) { scaledDelta = 0.040 + (rand() % 40) / 1000.0; }
            ev.new_time = lastNewDownTime + scaledDelta;
            if (!keyNewDownTimes[ev.stroke.code].empty()) {
                double prevDown = keyNewDownTimes[ev.stroke.code].back();
                double minCycle = 0.025; 
                if (ev.new_time - prevDown < minCycle) ev.new_time = prevDown + minCycle; 
            }
            lastOrigDownTime = ev.orig_time;
            lastNewDownTime = ev.new_time;
            allNewDownTimes.push_back(ev.new_time);
            keyNewDownTimes[ev.stroke.code].push_back(ev.new_time);
        }
    }

    struct DownTimes { double o; double n; };
    std::map<unsigned short, DownTimes> activeDowns;
    
    for (auto& ev : playQueue) {
        bool isUp = (ev.stroke.state & INTERCEPTION_KEY_UP) != 0;
        if (!isUp) { activeDowns[ev.stroke.code] = {ev.orig_time, ev.new_time}; } 
        else { 
            if (activeDowns.find(ev.stroke.code) != activeDowns.end()) {
                auto pd = activeDowns[ev.stroke.code];
                double holdTime = ev.orig_time - pd.o; 
                if (holdTime > 0.150) holdTime = 0.050 + (rand() % 30) / 1000.0;
                ev.new_time = pd.n + holdTime;
                auto it = std::lower_bound(allNewDownTimes.begin(), allNewDownTimes.end(), pd.n - 0.0001);
                if (it != allNewDownTimes.end()) {
                    int idx = std::distance(allNewDownTimes.begin(), it);
                    if (idx + 4 < (int)allNewDownTimes.size()) {
                        double maxUpTime = allNewDownTimes[idx + 4] - 0.008; 
                        if (ev.new_time > maxUpTime) {
                            ev.new_time = maxUpTime;
                            if (ev.new_time < pd.n + 0.010) ev.new_time = pd.n + 0.010;
                        }
                    }
                }
            } else { ev.new_time = lastNewDownTime + 0.020; }
        }
    }

    std::sort(playQueue.begin(), playQueue.end(), [](const KeyLog& a, const KeyLog& b) { return a.new_time < b.new_time; });
    double playbackStartTime = get_time();
    for (const auto& event : playQueue) {
        if (!running) break;
        double targetTime = playbackStartTime + event.new_time;
        double curr = get_time();
        if (targetTime > curr) PreciseSleep((targetTime - curr) * 1000.0);
        
        if ((event.stroke.state & INTERCEPTION_KEY_UP) == 0) {
            if (event.stroke.code == 0x39) last_key_was_space = true;
            else last_key_was_space = false;
        }
        interception_send(context, keyboard_device, (InterceptionStroke *)&event.stroke, 1);
    }
    is_playing_buffer = false;
}

std::wstring GetNextLineFromPool(std::vector<std::wstring>& pool, size_t& index) {
    if (pool.empty()) return L"";
    if (index >= pool.size()) {
        index = 0;
        std::shuffle(pool.begin(), pool.end(), std::mt19937(std::random_device{}()));
    }
    
    size_t attempts = 0;
    std::wstring selected = pool[index++];
    
    while (pool.size() > 1 && IsRecentlySent(selected) && attempts < pool.size()) {
        if (index >= pool.size()) {
            index = 0;
            std::shuffle(pool.begin(), pool.end(), std::mt19937(std::random_device{}()));
        }
        selected = pool[index++];
        attempts++;
    }
    
    return selected;
}

// --- ПОТОК ПЕЧАТИ ---
void TypingThread() {
    std::vector<ActiveKey> active_keys;
    auto next_char_time = std::chrono::high_resolution_clock::now();
    int burst_remaining = 0;
    double burst_saved_time = 0.0;

    while (running) {
        auto now = std::chrono::high_resolution_clock::now();

        if (!is_typing && !is_playing_buffer) {
            
            if (autotyper_running) {
                if (stop_requested) {
                    autotyper_running = false;
                    stop_requested = false;
                    current_turn = 2; 
                    send_field5_next = false;
                    
                    std::wstring title = L"Chaos Autotyper - [ОЖИДАНИЕ 8]";
                    SetWindowTextW(hwndMain, title.c_str());
                    continue;
                } 

                if (cfg_use_delay.load()) {
                    int delay_ms = cfg_delay_min.load() + (rand() % (std::max(1, cfg_delay_max.load() - cfg_delay_min.load())));
                    for (int s = 0; s < delay_ms; s += 10) {
                        if (stop_requested || !running) break;
                        PreciseSleep(10);
                    }
                }

                if (stop_requested || !running) {
                    autotyper_running = false;
                    stop_requested = false;
                    current_turn = 2;
                    send_field5_next = false;
                    std::wstring title = L"Chaos Autotyper - [ОЖИДАНИЕ 8]";
                    SetWindowTextW(hwndMain, title.c_str());
                    continue;
                }

                std::lock_guard<std::mutex> lock(data_mutex);
                std::wstring selected_line = L"";

                if (send_field5_next.load() && !pool_field5.empty()) {
                    selected_line = GetNextLineFromPool(pool_field5, index_field5);
                    send_field5_next = false;
                    current_turn = 3; 
                }
                else if (current_turn.load() == 2) {
                    selected_line = GetNextLineFromPool(pool_field2, index_field2);

                    if (!selected_line.empty()) {
                        if (!pool_field5.empty() && (rand() % 100) < cfg_comb5_chance.load()) {
                            std::wstring addon = GetNextLineFromPool(pool_field5, index_field5);
                            if (!addon.empty()) {
                                if (rand() % 2 == 0) selected_line = addon + L" " + selected_line; 
                                else selected_line = selected_line + L" " + addon;                 
                            }
                        }

                        if (!pool_field5.empty() && (rand() % 100) < cfg_follow5_chance.load()) {
                            send_field5_next = true;
                        }
                    }

                    if (!send_field5_next.load()) {
                        current_turn = 3;
                    }
                }
                else {
                    selected_line = GetNextLineFromPool(pool_field3, index_field3);
                    current_turn = 2; 
                }

                if (!selected_line.empty()) {
                    RecordSentPhrase(selected_line);

                    while (!selected_line.empty() && selected_line.back() == L' ') selected_line.pop_back();
                    while (!selected_line.empty() && selected_line.front() == L' ') selected_line.erase(selected_line.begin());

                    bool is_female = IsFemalePhrase(selected_line);

                    if (!is_female && cfg_use_augment.load() && !pool_augment.empty()) {
                        if ((rand() % 100) < cfg_augment_chance.load()) {
                            int count = 1 + (rand() % 3);
                            for (int i = 0; i < count; ++i) {
                                std::wstring candidate = pool_augment[rand() % pool_augment.size()];
                                if (selected_line.find(candidate) == std::wstring::npos) {
                                    if (rand() % 2 == 0) selected_line = candidate + L" " + selected_line;
                                    else selected_line = selected_line + L" " + candidate;
                                }
                            }
                        }
                    }

                    if ((rand() % 100) < cfg_swear_chance.load()) { selected_line += L" нахуй"; }

                    std::wstring processed = ProcessAndSplitText(selected_line);

                    if (cfg_auto_enter.load()) text_to_type = processed + L"\n";
                    else text_to_type = processed + L" ";
                    
                    current_index = 0;
                    is_typing = true;
                    burst_remaining = 0; 
                    burst_saved_time = 0.0;

                    std::wstring disp = processed;
                    for (auto& c : disp) { if (c == L'\n') c = L'|'; }
                    if (disp.length() > 45) disp = disp.substr(0, 42) + L"..."; 
                    {
                        std::lock_guard<std::mutex> lock(overlay_mutex);
                        overlay_text = disp;
                    }
                    POINT pt;
                    if (GetCursorPos(&pt)) {
                        int w = (int)disp.length() * 8 + 18;
                        if (w < 130) w = 130;
                        SetWindowPos(hwndOverlay, HWND_TOPMOST, pt.x + 15, pt.y + 15, w, 24, SWP_SHOWWINDOW | SWP_NOACTIVATE);
                        InvalidateRect(hwndOverlay, NULL, TRUE);
                    }
                }
                now = std::chrono::high_resolution_clock::now();
                next_char_time = now;
            } else {
                bool has_buffer = false;
                { std::lock_guard<std::mutex> lock(buffer_mutex); has_buffer = !buffered_keys.empty(); }
                if (has_buffer) PlayBufferedKeys();
            }
        }

        for (auto it = active_keys.begin(); it != active_keys.end(); ) {
            if (now >= it->releaseTime) {
                InterceptionKeyStroke stroke = { 0 };
                stroke.code = it->scanCode;
                stroke.state = INTERCEPTION_KEY_UP;
                interception_send(context, keyboard_device, (InterceptionStroke*)&stroke, 1);
                if (it->shift & 1) {
                    InterceptionKeyStroke shift_stroke = { 0 };
                    shift_stroke.code = MapVirtualKeyW(VK_SHIFT, MAPVK_VK_TO_VSC);
                    shift_stroke.state = INTERCEPTION_KEY_UP;
                    interception_send(context, keyboard_device, (InterceptionStroke*)&shift_stroke, 1);
                }
                it = active_keys.erase(it);
            } else { ++it; }
        }

        if (is_typing && current_index < text_to_type.length() && keyboard_device != 0) {
            if (now >= next_char_time) {
                wchar_t ch = text_to_type[current_index];
                if (ch == L'\r') { current_index++; continue; }
                if (ch == L' ') last_key_was_space = true;
                else if (ch != L'\n') last_key_was_space = false;

                UINT scan = 0; BYTE shift = 0;
                if (ch == L'\n') scan = 0x1C; 
                else if (ch == L' ') scan = 0x39;
                else {
                    SHORT vk_state = VkKeyScanW(ch);
                    if (vk_state != -1) {
                        BYTE vk = LOBYTE(vk_state);
                        shift = HIBYTE(vk_state);
                        scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
                    } else { current_index++; continue; }
                }

                bool key_already_pressed = false;
                for (const auto& ak : active_keys) {
                    if (ak.scanCode == scan) { key_already_pressed = true; break; }
                }

                if (key_already_pressed) {
                    next_char_time = now + std::chrono::milliseconds(10); 
                } else {
                    int hold_ms = 40 + (rand() % 51); 

                    if (shift & 1) {
                        InterceptionKeyStroke shift_stroke = { 0 };
                        shift_stroke.code = MapVirtualKeyW(VK_SHIFT, MAPVK_VK_TO_VSC);
                        shift_stroke.state = INTERCEPTION_KEY_DOWN;
                        interception_send(context, keyboard_device, (InterceptionStroke*)&shift_stroke, 1);
                    }

                    InterceptionKeyStroke stroke = { 0 };
                    stroke.code = scan;
                    stroke.state = INTERCEPTION_KEY_DOWN;
                    interception_send(context, keyboard_device, (InterceptionStroke*)&stroke, 1);

                    ActiveKey ak;
                    ak.scanCode = scan;
                    ak.shift = shift;
                    ak.releaseTime = now + std::chrono::milliseconds(hold_ms);
                    active_keys.push_back(ak);

                    current_index++;

                    if (burst_remaining <= 0) {
                        int r = rand() % 100;
                        if (r < 30) burst_remaining = 1;       
                        else if (r < 65) burst_remaining = 2;  
                        else if (r < 90) burst_remaining = 3;  
                        else burst_remaining = 4;              
                        size_t chars_left = text_to_type.length() - current_index;
                        if (burst_remaining > (int)chars_left) burst_remaining = (int)chars_left;
                        if (burst_remaining <= 0) burst_remaining = 1;
                        burst_saved_time = 0.0;
                    }

                    double ms_per_char_val = MS_PER_CHAR.load();
                    double delay_for_this_char = ms_per_char_val;
                    if (burst_remaining > 1) {
                        delay_for_this_char = 2.0 + (rand() % 3); 
                        burst_saved_time += (ms_per_char_val - delay_for_this_char);
                        burst_remaining--;
                    } else {
                        delay_for_this_char = ms_per_char_val + burst_saved_time;
                        if (delay_for_this_char < 4.0) delay_for_this_char = 4.0;
                        burst_remaining = 0;
                        burst_saved_time = 0.0;
                    }
                    next_char_time = now + std::chrono::microseconds(static_cast<long long>(delay_for_this_char * 1000.0));
                }
            }
        } else if (is_typing) {
            if (current_index >= text_to_type.length() && active_keys.empty()) {
                is_typing = false;
                text_to_type.clear();
                current_index = 0;
                
                { std::lock_guard<std::mutex> lock(overlay_mutex); overlay_text.clear(); }
                ShowWindow(hwndOverlay, SW_HIDE);
            }
        }
        PreciseSleep(0.5);
    }
}

// --- ПОТОК ПЕРЕХВАТА НАЖАТИЙ КЛАВИАТУРЫ ---
void InterceptionThread() {
    context = interception_create_context();
    interception_set_filter(context, interception_is_keyboard, INTERCEPTION_FILTER_KEY_DOWN | INTERCEPTION_FILTER_KEY_UP);
    
    InterceptionStroke stroke;
    static auto last_toggle_time = std::chrono::high_resolution_clock::now() - std::chrono::seconds(1);

    while (running && interception_receive(context, keyboard_device = interception_wait(context), &stroke, 1) > 0) {
        if (interception_is_keyboard(keyboard_device)) {
            InterceptionKeyStroke &key_stroke = (InterceptionKeyStroke &)stroke;
            
            UINT f4_sc = MapVirtualKeyW(VK_F4, MAPVK_VK_TO_VSC);
            bool is_toggle_key = (key_stroke.code == SCAN_F4 || key_stroke.code == f4_sc);

            if (is_toggle_key) {
                if ((key_stroke.state & INTERCEPTION_KEY_UP) == 0) { 
                    auto now = std::chrono::high_resolution_clock::now();
                    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_toggle_time).count();
                    
                    if (elapsed > 300) { 
                        last_toggle_time = now;
                        script_active = !script_active;
                        
                        std::wstring title = script_active ? L"Chaos Autotyper - [РАБОТАЕТ]" : L"Chaos Autotyper - [ВЫКЛЮЧЕН]";
                        SetWindowTextW(hwndMain, title.c_str());
                        
                        std::wstring btnText = script_active ? L"СТАТУС: ВКЛЮЧЕН (АВТОТАЙПЕР АКТИВЕН)" : L"СТАТУС: ВЫКЛЮЧЕН (КЛАВИША 8 РАБОТАЕТ КАК ОБЫЧНО)";
                        SetWindowTextW(hBtnLoad, btnText.c_str());
                        
                        std::thread([](bool active) {
                            if (active) Beep(950, 130); 
                            else Beep(550, 130);        
                        }, script_active.load()).detach();
                        
                        if (!script_active) {
                            is_typing = false; is_playing_buffer = false;
                            autotyper_running = false; stop_requested = false;
                            current_turn = 2; send_field5_next = false;
                            { std::lock_guard<std::mutex> lock(buffer_mutex); buffered_keys.clear(); }
                            { std::lock_guard<std::mutex> lock(overlay_mutex); overlay_text.clear(); }
                            ShowWindow(hwndOverlay, SW_HIDE);
                        }
                    }
                }
                continue; 
            }

            if (!script_active) {
                interception_send(context, keyboard_device, &stroke, 1);
                continue;
            }

            if (key_stroke.code == SCAN_HOME && (key_stroke.state == INTERCEPTION_KEY_DOWN || key_stroke.state == (INTERCEPTION_KEY_DOWN | INTERCEPTION_KEY_E0))) {
                is_paused = !is_paused;
                std::wstring title = is_paused ? L"Chaos Autotyper - [ПАУЗА]" : L"Chaos Autotyper - [РАБОТАЕТ]";
                SetWindowTextW(hwndMain, title.c_str());
                continue; 
            }

            if (is_paused) {
                interception_send(context, keyboard_device, &stroke, 1);
                continue; 
            }

            if (key_stroke.code == SCAN_8) { 
                if ((key_stroke.state & INTERCEPTION_KEY_UP) == 0) { 
                    if (!autotyper_running) {
                        autotyper_running = true;
                        stop_requested = false;
                        SetWindowTextW(hwndMain, L"Chaos Autotyper - [ИДЕТ ПЕЧАТЬ ЦИКЛА ФРАЗ]");
                    } else {
                        stop_requested = true;
                        SetWindowTextW(hwndMain, L"Chaos Autotyper - [ПЛАВНЫЙ СТОП... ТЕКСТ ДОПЕЧАТЫВАЕТСЯ]");
                    }
                }
                continue; 
            }

            if (key_stroke.code == SCAN_F11 && (key_stroke.state == INTERCEPTION_KEY_DOWN || key_stroke.state == (INTERCEPTION_KEY_DOWN | INTERCEPTION_KEY_E0))) {
                ShellExecuteW(NULL, L"open", L"notepad.exe", L"main.cpp", NULL, SW_SHOW);
                continue; 
            }

            bool is_busy = is_typing || autotyper_running || is_playing_buffer;

            if (is_busy) {
                KeyLog log; log.stroke = key_stroke;
                std::lock_guard<std::mutex> lock(buffer_mutex);
                static double buffer_start_time = 0.0;
                if (buffered_keys.empty()) buffer_start_time = get_time();
                log.orig_time = get_time() - buffer_start_time;
                log.new_time = 0.0;
                buffered_keys.push_back(log);
                continue; 
            } else {
                if ((key_stroke.state & INTERCEPTION_KEY_UP) == 0) {
                    if (key_stroke.code == 0x39) last_key_was_space = true;
                    else last_key_was_space = false;
                }
            }
        }
        interception_send(context, keyboard_device, &stroke, 1);
    }
    interception_destroy_context(context);
}

std::vector<std::wstring> split_lines(const std::wstring& text) {
    std::vector<std::wstring> lines; std::wstring current;
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n') {
            if (!current.empty()) { lines.push_back(current); current.clear(); }
        } else { current += c; }
    }
    if (!current.empty()) lines.push_back(current);
    return lines;
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps); RECT rc; GetClientRect(hwnd, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(18, 20, 28)); FillRect(hdc, &rc, bg); DeleteObject(bg);
            HBRUSH brBorder = CreateSolidBrush(RGB(45, 55, 75)); FrameRect(hdc, &rc, brBorder); DeleteObject(brBorder);
            SetTextColor(hdc, RGB(135, 185, 255)); SetBkMode(hdc, TRANSPARENT); SelectObject(hdc, hFontGlobal);
            std::wstring local_txt; { std::lock_guard<std::mutex> lock(overlay_mutex); local_txt = overlay_text; }
            rc.left += 8; DrawTextW(hdc, local_txt.c_str(), -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            EndPaint(hwnd, &ps); return 0;
        }
        case WM_ERASEBKGND: return 1;
        default: return DefWindowProc(hwnd, msg, wParam, lParam);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            hBkgBrush = CreateSolidBrush(RGB(14, 16, 22)); 
            hEditBrush = CreateSolidBrush(RGB(26, 29, 38)); 

            CreateWindowW(L"STATIC", L"Поле 1 (Не задействовано):", WS_CHILD | WS_VISIBLE, 15, 5, 250, 18, hwnd, NULL, NULL, NULL);
            hEditField1 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 15, 25, 310, 110, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Поле 2 (Основная очередь №1):", WS_CHILD | WS_VISIBLE, 340, 5, 250, 18, hwnd, NULL, NULL, NULL);
            hEditField2 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 340, 25, 310, 110, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Поле 3 (Основная очередь №2):", WS_CHILD | WS_VISIBLE, 665, 5, 250, 18, hwnd, NULL, NULL, NULL);
            hEditField3 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 665, 25, 310, 110, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Поле 4 (Не задействовано):", WS_CHILD | WS_VISIBLE, 15, 145, 250, 18, hwnd, NULL, NULL, NULL);
            hEditField4 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 15, 165, 310, 110, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Поле 5 (Дополнения к Полю 2):", WS_CHILD | WS_VISIBLE, 340, 145, 250, 18, hwnd, NULL, NULL, NULL);
            hEditField5 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 340, 165, 310, 110, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Список доп. слов (Augment):", WS_CHILD | WS_VISIBLE, 665, 145, 250, 18, hwnd, NULL, NULL, NULL);
            hEditAugment = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 665, 165, 310, 110, hwnd, NULL, NULL, NULL);
            
            SendMessage(hEditField1, EM_SETLIMITTEXT, 0, 0);
            SendMessage(hEditField2, EM_SETLIMITTEXT, 0, 0);
            SendMessage(hEditField3, EM_SETLIMITTEXT, 0, 0);
            SendMessage(hEditField4, EM_SETLIMITTEXT, 0, 0);
            SendMessage(hEditField5, EM_SETLIMITTEXT, 0, 0);
            SendMessage(hEditAugment, EM_SETLIMITTEXT, 0, 0);

            int base_y = 295;
            CreateWindowW(L"STATIC", L"Скорость WPM:", WS_CHILD | WS_VISIBLE, 15, base_y, 100, 18, hwnd, NULL, NULL, NULL);
            hEditWPM = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"600", WS_CHILD | WS_VISIBLE | ES_NUMBER, 120, base_y - 2, 45, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Общий шанс:", WS_CHILD | WS_VISIBLE, 180, base_y, 90, 18, hwnd, NULL, NULL, NULL);
            hEditTypo = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"35", WS_CHILD | WS_VISIBLE | ES_NUMBER, 275, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Сдвиг пробела:", WS_CHILD | WS_VISIBLE, 325, base_y, 110, 18, hwnd, NULL, NULL, NULL);
            hEditSpace = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"25", WS_CHILD | WS_VISIBLE | ES_NUMBER, 440, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Залипание:", WS_CHILD | WS_VISIBLE, 490, base_y, 80, 18, hwnd, NULL, NULL, NULL);
            hEditSticky = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"0", WS_CHILD | WS_VISIBLE | ES_NUMBER, 575, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Свап букв:", WS_CHILD | WS_VISIBLE, 625, base_y, 80, 18, hwnd, NULL, NULL, NULL);
            hEditSwap = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"50", WS_CHILD | WS_VISIBLE | ES_NUMBER, 710, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Промахи:", WS_CHILD | WS_VISIBLE, 760, base_y, 70, 18, hwnd, NULL, NULL, NULL);
            hEditMiss = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"50", WS_CHILD | WS_VISIBLE | ES_NUMBER, 835, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            base_y += 30;
            CreateWindowW(L"STATIC", L"Вставка мата:", WS_CHILD | WS_VISIBLE, 15, base_y, 95, 18, hwnd, NULL, NULL, NULL);
            hEditSwear = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"20", WS_CHILD | WS_VISIBLE | ES_NUMBER, 115, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Ошибок / слово:", WS_CHILD | WS_VISIBLE, 165, base_y, 110, 18, hwnd, NULL, NULL, NULL);
            hEditChaos = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"1", WS_CHILD | WS_VISIBLE | ES_NUMBER, 280, base_y - 2, 30, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Шанс доп. слов:", WS_CHILD | WS_VISIBLE, 325, base_y, 115, 18, hwnd, NULL, NULL, NULL);
            hEditAugChance = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"50", WS_CHILD | WS_VISIBLE | ES_NUMBER, 445, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Пауза Мин (мс):", WS_CHILD | WS_VISIBLE, 495, base_y, 110, 18, hwnd, NULL, NULL, NULL);
            hEditDelayMin = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"2000", WS_CHILD | WS_VISIBLE | ES_NUMBER, 610, base_y - 2, 50, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Макс (мс):", WS_CHILD | WS_VISIBLE, 670, base_y, 70, 18, hwnd, NULL, NULL, NULL);
            hEditDelayMax = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"4000", WS_CHILD | WS_VISIBLE | ES_NUMBER, 745, base_y - 2, 50, 20, hwnd, NULL, NULL, NULL);

            base_y += 30;
            CreateWindowW(L"STATIC", L"Соединить Поле 5 к Полю 2 (%):", WS_CHILD | WS_VISIBLE, 15, base_y, 230, 18, hwnd, NULL, NULL, NULL);
            hEditComb5 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"8", WS_CHILD | WS_VISIBLE | ES_NUMBER, 250, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Поле 5 следом за Полем 2 (%):", WS_CHILD | WS_VISIBLE, 310, base_y, 230, 18, hwnd, NULL, NULL, NULL);
            hEditFollow5 = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"15", WS_CHILD | WS_VISIBLE | ES_NUMBER, 545, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            base_y += 30;
            hCheckAutoEnter = CreateWindowW(L"BUTTON", L"Отправлять Enter в конце фраз", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 15, base_y, 220, 20, hwnd, NULL, NULL, NULL);
            SendMessage(hCheckAutoEnter, BM_SETCHECK, BST_CHECKED, 0); 

            hCheckUseAugment = CreateWindowW(L"BUTTON", L"Включить доп. слова (Augment)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 250, base_y, 240, 20, hwnd, NULL, NULL, NULL);
            SendMessage(hCheckUseAugment, BM_SETCHECK, BST_CHECKED, 0);

            hCheckUseDelay = CreateWindowW(L"BUTTON", L"Пауза между отправками фраз в цикле", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 510, base_y, 280, 20, hwnd, NULL, NULL, NULL);
            SendMessage(hCheckUseDelay, BM_SETCHECK, BST_CHECKED, 0);

            base_y += 25;
            hCheckSmartSplit = CreateWindowW(L"BUTTON", L"Включить умное разделение фраз (Enter перед 'каждый раз' и т.д.)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 15, base_y, 480, 20, hwnd, NULL, NULL, NULL);
            SendMessage(hCheckSmartSplit, BM_SETCHECK, BST_CHECKED, 0);

            base_y += 25;
            hCheckWordSplit = CreateWindowW(L"BUTTON", L"Рандомное разделение (Enter каждые N слов):", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 15, base_y, 330, 20, hwnd, NULL, NULL, NULL);
            SendMessage(hCheckWordSplit, BM_SETCHECK, BST_UNCHECKED, 0);

            CreateWindowW(L"STATIC", L"Мин:", WS_CHILD | WS_VISIBLE, 355, base_y, 30, 18, hwnd, NULL, NULL, NULL);
            hEditWordSplitMin = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"2", WS_CHILD | WS_VISIBLE | ES_NUMBER, 388, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            CreateWindowW(L"STATIC", L"Макс:", WS_CHILD | WS_VISIBLE, 432, base_y, 38, 18, hwnd, NULL, NULL, NULL);
            hEditWordSplitMax = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"4", WS_CHILD | WS_VISIBLE | ES_NUMBER, 473, base_y - 2, 35, 20, hwnd, NULL, NULL, NULL);

            base_y += 32;
            hBtnLoad = CreateWindow(L"BUTTON", L"СИНХРОНИЗИРОВАТЬ И ПРИМЕНИТЬ НАСТРОЙКИ ОЧЕРЕДИ", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 15, base_y, 960, 42, hwnd, (HMENU)4, NULL, NULL);
            
            EnumChildWindows(hwnd, [](HWND child, LPARAM lp) -> BOOL {
                SendMessageW(child, WM_SETFONT, (WPARAM)hFontGlobal, TRUE);
                return TRUE;
            }, 0);
            break;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wParam; SetTextColor(hdc, RGB(120, 170, 245)); SetBkColor(hdc, RGB(14, 16, 22)); return (LRESULT)hBkgBrush;
        }
        case WM_CTLCOLOREDIT: {
            HDC hdc = (HDC)wParam; SetTextColor(hdc, RGB(235, 240, 250)); SetBkColor(hdc, RGB(26, 29, 38)); return (LRESULT)hEditBrush;
        }

        case WM_COMMAND: {
            if (LOWORD(wParam) == 4) { 
                wchar_t bWPM[16], bTypo[16], bSpace[16], bSticky[16], bSwap[16], bMiss[16], bSwear[16], bChaos[16], bAugC[16], bDMin[16], bDMax[16], bC5[16], bF5[16];
                wchar_t bWSMin[16], bWSMax[16];
                
                GetWindowTextW(hEditWPM, bWPM, 16); GetWindowTextW(hEditTypo, bTypo, 16); GetWindowTextW(hEditSpace, bSpace, 16);
                GetWindowTextW(hEditSticky, bSticky, 16); GetWindowTextW(hEditSwap, bSwap, 16); GetWindowTextW(hEditMiss, bMiss, 16);
                GetWindowTextW(hEditSwear, bSwear, 16); GetWindowTextW(hEditChaos, bChaos, 16); GetWindowTextW(hEditAugChance, bAugC, 16);
                GetWindowTextW(hEditDelayMin, bDMin, 16); GetWindowTextW(hEditDelayMax, bDMax, 16);
                GetWindowTextW(hEditComb5, bC5, 16); GetWindowTextW(hEditFollow5, bF5, 16);
                GetWindowTextW(hEditWordSplitMin, bWSMin, 16);
                GetWindowTextW(hEditWordSplitMax, bWSMax, 16);

                double targetWpm = std::max(10.0, _wtof(bWPM));
                MS_PER_CHAR.store(60000.0 / (targetWpm * 5.0));
                cfg_typo_chance.store(_wtoi(bTypo));
                cfg_space_chance.store(_wtoi(bSpace));
                cfg_sticky_chance.store(0); 
                cfg_swap_chance.store(_wtoi(bSwap));
                cfg_miss_chance.store(_wtoi(bMiss));
                cfg_swear_chance.store(_wtoi(bSwear));
                cfg_chaos_level.store(std::max(1, _wtoi(bChaos)));
                cfg_augment_chance.store(_wtoi(bAugC));
                cfg_delay_min.store(_wtoi(bDMin));
                cfg_delay_max.store(_wtoi(bDMax));
                cfg_comb5_chance.store(_wtoi(bC5));
                cfg_follow5_chance.store(_wtoi(bF5));

                int wsMin = std::max(1, _wtoi(bWSMin));
                int wsMax = std::max(wsMin, _wtoi(bWSMax));
                cfg_word_split_min.store(wsMin);
                cfg_word_split_max.store(wsMax);
                cfg_word_split_enabled.store(SendMessage(hCheckWordSplit, BM_GETCHECK, 0, 0) == BST_CHECKED);

                cfg_auto_enter.store(SendMessage(hCheckAutoEnter, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg_use_augment.store(SendMessage(hCheckUseAugment, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg_use_delay.store(SendMessage(hCheckUseDelay, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg_smart_split.store(SendMessage(hCheckSmartSplit, BM_GETCHECK, 0, 0) == BST_CHECKED);

                int l2 = GetWindowTextLengthW(hEditField2), l3 = GetWindowTextLengthW(hEditField3);
                int l5 = GetWindowTextLengthW(hEditField5), lAug = GetWindowTextLengthW(hEditAugment);

                std::vector<std::wstring> v2, v3, v5, vAug;
                if (l2 > 0)   { wchar_t* b = new wchar_t[l2+1];   GetWindowTextW(hEditField2, b, l2+1);   v2 = split_lines(b);   delete[] b; }
                if (l3 > 0)   { wchar_t* b = new wchar_t[l3+1];   GetWindowTextW(hEditField3, b, l3+1);   v3 = split_lines(b);   delete[] b; }
                if (l5 > 0)   { wchar_t* b = new wchar_t[l5+1];   GetWindowTextW(hEditField5, b, l5+1);   v5 = split_lines(b);   delete[] b; }
                if (lAug > 0) { wchar_t* b = new wchar_t[lAug+1]; GetWindowTextW(hEditAugment, b, lAug+1); vAug = split_lines(b); delete[] b; }

                std::mt19937 rng(std::random_device{}());
                if (!v2.empty()) std::shuffle(v2.begin(), v2.end(), rng);
                if (!v3.empty()) std::shuffle(v3.begin(), v3.end(), rng);
                if (!v5.empty()) std::shuffle(v5.begin(), v5.end(), rng);

                {
                    std::lock_guard<std::mutex> lock(data_mutex);
                    pool_field2 = v2; 
                    pool_field3 = v3;
                    pool_field5 = v5;
                    pool_augment = vAug;
                    index_field2 = 0; 
                    index_field3 = 0;
                    index_field5 = 0;
                    recent_sent_phrases.clear();
                }

                is_typing = false;
                autotyper_running = false;
                stop_requested = false;
                current_turn = 2;
                send_field5_next = false;
                
                std::wstring btnText = script_active ? L"СТАТУС: ВКЛЮЧЕН (ОЧЕРЕДЬ КЛАССИЧЕСКАЯ: ПОЛЕ 2 -> ПОЛЕ 3)" : L"СТАТУС: ВЫКЛЮЧЕН";
                SetWindowTextW(hBtnLoad, btnText.c_str());
            }
            break;
        }
        case WM_DESTROY: {
            running = false;
            if (hBkgBrush) DeleteObject(hBkgBrush);
            if (hEditBrush) DeleteObject(hEditBrush);
            if (hFontGlobal) DeleteObject(hFontGlobal);
            PostQuitMessage(0);
            break;
        }
        default: return DefWindowProc(hwnd, msg, wParam, lParam);
    }
    return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    srand(static_cast<unsigned int>(time(NULL)));
    timeBeginPeriod(1);

    hFontGlobal = CreateFontW(15, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    WNDCLASSEX wc = { 0 }; wc.cbSize = sizeof(WNDCLASSEX); wc.lpfnWndProc = WndProc; wc.hInstance = hInstance;
    wc.lpszClassName = L"ChaosTyperClass"; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    hBkgBrush = CreateSolidBrush(RGB(14, 16, 22)); wc.hbrBackground = hBkgBrush; RegisterClassEx(&wc);
    
    WNDCLASSEX wco = { 0 }; wco.cbSize = sizeof(WNDCLASSEX); wco.lpfnWndProc = OverlayWndProc; wco.hInstance = hInstance;
    wco.lpszClassName = L"ChaosTyperOverlayClass"; wco.hCursor = LoadCursor(NULL, IDC_ARROW); RegisterClassEx(&wco);

    hwndMain = CreateWindowEx(0, L"ChaosTyperClass", L"Chaos Autotyper - [ОЖИДАНИЕ 8]", 
        WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 1005, 600, NULL, NULL, hInstance, NULL);
    
    hwndOverlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        L"ChaosTyperOverlayClass", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);

    ShowWindow(hwndMain, nCmdShow);
    UpdateWindow(hwndMain);
    
    std::thread interception_worker(InterceptionThread);
    std::thread typing_worker(TypingThread);
    
    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    
    running = false;
    if (interception_worker.joinable()) interception_worker.detach(); 
    if (typing_worker.joinable()) typing_worker.join();
    
    timeEndPeriod(1);
    return msg.wParam;
}
