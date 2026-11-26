#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace geode::prelude;

struct Input { int tick; bool down; bool p1; };

constexpr int MAX_WINDOW = 13;   // окна шире не считаются
constexpr int AFTER = 360;       // сколько тиков надо прожить после клика (1.5 сек)

class $modify(FPPlayLayer, PlayLayer) {
    struct Fields {
        std::vector<Input> record;   // текущая попытка
        std::vector<Input> macro;    // последнее полное прохождение
        std::vector<Input> run;      // запись со сдвигом
        std::vector<int> presses;    // индексы нажатий в macro
        std::array<int, 8> rows{};
        std::string key;

        bool analyzing = false, calibrating = false;
        bool injecting = false, done = false, ok = false;
        int stepTick = 0, next = 0, horizon = 0;
        int click = 0, shift = 0, left = 0, right = 0;

        CCLabelBMFont* panel = nullptr;
    };

    int currentTick() {
        return static_cast<int>(std::llround(m_gameState.m_levelTime * 240.0));
    }

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        auto f = m_fields.self();
        f->key = fmt::format("{}-{}", level->m_levelID.value(), std::string(level->m_levelName));

        auto data = Mod::get()->getSavedValue<std::vector<int>>("macro-" + f->key);
        for (size_t i = 0; i + 2 < data.size(); i += 3) {
            f->macro.push_back({ data[i], data[i + 1] != 0, data[i + 2] != 0 });
        }

        f->panel = CCLabelBMFont::create("", "bigFont.fnt");
        f->panel->setAnchorPoint({ 0.f, 0.5f });
        f->panel->setPosition({ 5.f, CCDirector::get()->getWinSize().height / 2 });
        f->panel->setVisible(false);
        this->addChild(f->panel, 1000);
        return true;
    }

    void showText(std::string const& text) {
        auto f = m_fields.self();
        if (!f->panel) return;
        auto mod = Mod::get();
        f->panel->setString(text.c_str());
        f->panel->setScale(static_cast<float>(mod->getSettingValue<double>("scale")));
        f->panel->setOpacity(static_cast<GLubyte>(mod->getSettingValue<int64_t>("opacity")));
        f->panel->setVisible(true);
    }

    void showTable() {
        auto f = m_fields.self();
        auto r = Mod::get()->getSavedValue<std::vector<int>>("rows-" + f->key);
        if (r.size() != 8) {
            this->showText("Pause -> Analyze");
            return;
        }
        static constexpr char const* names[8] = {
            "1 (240)", "2 (120)", "3-4 (80-60)", "5 (48)",
            "6-7 (40-34)", "8-9 (30-27)", "10-11 (24-22)", "12-13 (20-18)"
        };
        // bigFont не содержит кириллицу, поэтому текст на экране латиницей
        std::string text = "Ticks (FPS): clicks\n";
        for (int i = 0; i < 8; i++) text += fmt::format("{}: {}\n", names[i], r[i]);
        this->showText(text);
    }

    // ---------- запись ----------
    void recordInput(bool down, bool p1) {
        auto f = m_fields.self();
        if (m_isTestMode || m_isPracticeMode || m_level->isPlatformer()) return;
        f->record.push_back({ f->stepTick, down, p1 });
    }

    // ---------- повтор ----------
    void send(bool down, bool p1) {
        auto f = m_fields.self();
        f->injecting = true;
        this->handleButton(down, 1, p1);
        f->injecting = false;
    }

    void step() {
        auto f = m_fields.self();
        f->stepTick = this->currentTick();
        if (!f->analyzing || f->done) return;

        while (f->next < static_cast<int>(f->run.size()) && f->run[f->next].tick <= f->stepTick) {
            auto in = f->run[f->next++];
            this->send(in.down, in.p1);
        }
        if (f->stepTick >= f->horizon) {
            f->done = true;
            f->ok = true;
        }
    }

    // сдвигает клик (нажатие и отпускание вместе); false, если сдвиг невозможен
    bool buildRun(int pressIndex, int shift) {
        auto f = m_fields.self();
        f->run = f->macro;
        auto const press = f->macro[pressIndex];

        int prev = -1, release = -1, nextPress = -1;
        for (int i = 0; i < static_cast<int>(f->macro.size()); i++) {
            auto const& in = f->macro[i];
            if (in.p1 != press.p1) continue;
            if (i < pressIndex) prev = i;
            else if (i > pressIndex && !in.down && release < 0) release = i;
            else if (i > pressIndex && in.down && release >= 0) { nextPress = i; break; }
        }

        int newTick = press.tick + shift;
        if (newTick < 0 || (prev >= 0 && newTick <= f->macro[prev].tick)) return false;
        f->run[pressIndex].tick = newTick;

        if (release >= 0) {
            int newRelease = f->macro[release].tick + shift;
            if (nextPress >= 0 && newRelease >= f->macro[nextPress].tick) return false;
            f->run[release].tick = newRelease;
        }

        std::stable_sort(f->run.begin(), f->run.end(),
            [](Input const& a, Input const& b) { return a.tick < b.tick; });
        f->horizon = press.tick + AFTER;
        return true;
    }

    void restartRun() {
        auto f = m_fields.self();
        f->done = false;
        f->ok = false;
        f->next = 0;
        this->resetLevel();
        this->send(false, true);
        this->send(false, false);
    }

    void startAnalysis() {
        auto f = m_fields.self();
        if (m_isTestMode || m_isPracticeMode || f->macro.empty()) {
            Notification::create("Сначала пройди уровень в обычном режиме")->show();
            return;
        }
        f->presses.clear();
        for (int i = 0; i < static_cast<int>(f->macro.size()); i++) {
            if (f->macro[i].down) f->presses.push_back(i);
        }
        f->rows.fill(0);
        f->click = 0;
        f->analyzing = true;
        f->calibrating = true;
        f->run = f->macro;
        f->horizon = f->macro.back().tick + AFTER;
        this->showText("Checking replay...");
        this->restartRun();
    }

    void stopAnalysis() {
        auto f = m_fields.self();
        if (!f->analyzing) return;
        f->analyzing = false;
        f->panel->setVisible(false);
        this->resetLevel();
    }

    // запускает следующий возможный прогон или заканчивает анализ
    void advance() {
        auto f = m_fields.self();
        while (f->click < static_cast<int>(f->presses.size())) {
            int index = f->presses[f->click];
            if (f->shift < 0) {
                if (this->buildRun(index, f->shift)) break;
                f->shift = 1;
            }
            else {
                if (this->buildRun(index, f->shift)) break;
                this->finishClick();
            }
        }

        if (f->click >= static_cast<int>(f->presses.size())) {
            f->analyzing = false;
            std::vector<int> rows(f->rows.begin(), f->rows.end());
            Mod::get()->setSavedValue("rows-" + f->key, rows);
            this->resetLevel();
            this->showTable();
            Notification::create("Анализ готов")->show();
            this->pauseGame(false);
            return;
        }
        this->showText(fmt::format("Click {}/{}", f->click + 1, f->presses.size()));
        this->restartRun();
    }

    void finishClick() {
        auto f = m_fields.self();
        int width = f->left + f->right + 1;
        static constexpr int row[MAX_WINDOW + 1] = { -1, 0, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6, 7, 7 };
        if (width <= MAX_WINDOW) f->rows[row[width]]++;
        f->click++;
        f->shift = -1;
        f->left = f->right = 0;
    }

    void onRunEnd() {
        auto f = m_fields.self();
        if (f->calibrating) {
            if (!f->ok) {
                this->stopAnalysis();
                Notification::create("Повтор не совпал с прохождением, анализ отменён")->show();
                return;
            }
            f->calibrating = false;
            f->shift = -1;
            f->left = f->right = 0;
        }
        else {
            bool tooWide = f->left + f->right + 1 > MAX_WINDOW;
            if (f->shift < 0) {
                if (f->ok && !tooWide) { f->left++; f->shift--; }
                else if (tooWide) this->finishClick();
                else f->shift = 1;
            }
            else {
                if (f->ok && !tooWide) { f->right++; f->shift++; }
                else this->finishClick();
            }
        }
        this->advance();
    }

    // ---------- события игры ----------
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto f = m_fields.self();
        if (f->analyzing && object != m_anticheatSpike) {
            // настоящую смерть не вызываем, чтобы не менять статистику
            if (!f->done) { f->done = true; f->ok = false; }
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        auto f = m_fields.self();
        if (f->analyzing) {
            if (!f->done) { f->done = true; f->ok = true; }
            return;
        }
        if (!m_isTestMode && !m_isPracticeMode && !f->record.empty()) {
            f->macro = f->record;
            std::vector<int> data;
            for (auto const& in : f->macro) {
                data.insert(data.end(), { in.tick, in.down ? 1 : 0, in.p1 ? 1 : 0 });
            }
            Mod::get()->setSavedValue("macro-" + f->key, data);
            // старая таблица относится к прошлому прохождению
            Mod::get()->setSavedValue("rows-" + f->key, std::vector<int>{});
        }
        PlayLayer::levelComplete();
        if (Mod::get()->getSettingValue<bool>("enabled")) this->showTable();
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto f = m_fields.self();
        f->record.clear();
        f->stepTick = 0;
        if (!f->analyzing && f->panel) f->panel->setVisible(false);
    }
};

class $modify(FPGameLayer, GJBaseGameLayer) {
    FPPlayLayer* playLayer() {
        auto pl = PlayLayer::get();
        if (!pl || static_cast<GJBaseGameLayer*>(pl) != this) return nullptr;
        return static_cast<FPPlayLayer*>(pl);
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (auto pl = this->playLayer()) {
            auto f = pl->m_fields.self();
            // во время анализа настоящие клики игнорируются
            if (f->analyzing && !f->injecting) return;
            if (!f->analyzing && button == 1 && Mod::get()->getSettingValue<bool>("enabled")) {
                pl->recordInput(down, isPlayer1);
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (auto pl = this->playLayer()) pl->step();
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }

    void update(float dt) {
        auto pl = this->playLayer();
        if (!pl || !pl->m_fields->analyzing) {
            GJBaseGameLayer::update(dt);
            return;
        }
        int speed = static_cast<int>(Mod::get()->getSettingValue<int64_t>("speed"));
        for (int i = 0; i < speed; i++) {
            GJBaseGameLayer::update(1.f / 60.f);
            if (pl->m_fields->done) {
                pl->onRunEnd();
                break;
            }
        }
    }
};

class $modify(FPPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto menu = this->getChildByID("left-button-menu");
        if (!menu || !Mod::get()->getSettingValue<bool>("enabled")) return;

        this->addButton(menu, "Analyze", menu_selector(FPPauseLayer::onAnalyze));
        this->addButton(menu, "Stop", menu_selector(FPPauseLayer::onStop));
        this->addButton(menu, "FP cfg", menu_selector(FPPauseLayer::onConfig));
        menu->updateLayout();
    }

    void addButton(CCNode* menu, char const* text, SEL_MenuHandler callback) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(0.5f);
        menu->addChild(CCMenuItemSpriteExtra::create(sprite, this, callback));
    }

    void onAnalyze(CCObject*) {
        auto pl = static_cast<FPPlayLayer*>(PlayLayer::get());
        if (!pl) return;
        this->onResume(nullptr);
        pl->startAnalysis();
    }

    void onStop(CCObject*) {
        auto pl = static_cast<FPPlayLayer*>(PlayLayer::get());
        if (!pl) return;
        this->onResume(nullptr);
        pl->stopAnalysis();
    }

    void onConfig(CCObject*) { openSettingsPopup(Mod::get()); }
};
