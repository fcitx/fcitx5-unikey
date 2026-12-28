/*
 * SPDX-FileCopyrightText: 2026 Liam Lee
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 */
#include "testdir.h"
#include <algorithm>
#include <cstddef>
#include <deque>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/testing.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputmethodgroup.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <string>
#include <unistd.h>
#include <utility>

using namespace fcitx;

namespace {

const CapabilityFlags direct{CapabilityFlag::Preedit,
                             CapabilityFlag::SurroundingText};

// Applies commit and delete like a real client, and reports its text back
// `lag` keys late. Like Chromium, it drops a deletion when it has not reported
// its current text yet.
class TextField : public InputContext {
public:
    TextField(InputContextManager &manager, CapabilityFlags caps,
              size_t lag = 0)
        : InputContext(manager, "textfield"), lag_(lag) {
        created();
        setCapabilityFlags(caps);
        focusIn();
        catchUp();
    }
    ~TextField() override { destroy(); }
    const char *frontend() const override { return "test"; }

    // '<' is BackSpace, '|' is Return.
    void type(const std::string &keys) {
        for (char c : keys) {
            if (c == '|') {
                catchUp();
            }
            const Key key = c == '<'   ? Key(FcitxKey_BackSpace)
                            : c == '|' ? Key(FcitxKey_Return)
                                       : Key(static_cast<KeySym>(c));
            KeyEvent event(this, key);
            if (!keyEvent(event)) {
                if (c == '<') {
                    if (anchor_ != cursor_) {
                        insert("");
                    } else {
                        erase(-1, 1);
                    }
                } else {
                    insert(c == '|' ? "\n" : std::string(1, c));
                }
            }
            report();
        }
    }
    void click(size_t cursor) { select(cursor, cursor); }
    void select(size_t anchor, size_t cursor) {
        cursor_ = cursor;
        anchor_ = anchor;
        reset();
        catchUp();
    }

    // Inline completion: insert and select what follows the word.
    void complete(const std::string &t) {
        catchUp();
        const auto cursor = cursor_;
        insert(t);
        anchor_ = cursor;
        catchUp();
    }
    // A report with more to come, deletions do not work until then.
    void tellOnly(const std::string &t) {
        known_ = "\n";
        surroundingText().setText(t, utf8::length(t), utf8::length(t));
        updateSurroundingText();
    }
    void catchUp() {
        pending_.clear();
        do {
            tell({text, cursor_, anchor_});
        } while (known_ != text);
        // The next reports are late again.
        pending_.assign(lag_, {text, cursor_, anchor_});
    }

    // The client handles this key, so nothing may be held back.
    void settle() {
        catchUp();
        KeyEvent event(this, Key(FcitxKey_Home));
        FCITX_ASSERT(!keyEvent(event));
        catchUp();
    }

    std::string text;
    int preedits = 0;

protected:
    void commitStringImpl(const std::string &t) override { insert(t); }
    void deleteSurroundingTextImpl(int offset, unsigned int size) override {
        if (known_ == text) {
            erase(offset, size);
        }
    }
    void forwardKeyImpl(const ForwardKeyEvent & /*key*/) override {}
    void updatePreeditImpl() override {
        if (!inputPanel().clientPreedit().empty()) {
            preedits++;
        }
    }

private:
    struct State {
        std::string text;
        size_t cursor;
        size_t anchor;
        bool operator==(const State &) const = default;
    };

    void tell(const State &state) {
        told_ = state;
        known_ = state.text;
        surroundingText().setText(state.text, state.cursor, state.anchor);
        updateSurroundingText();
    }
    void report() {
        pending_.push_back({text, cursor_, anchor_});
        const auto state = pending_.front();
        pending_.pop_front();
        if (state != told_) {
            tell(state);
        }
    }
    void insert(const std::string &t) {
        const auto begin = std::min(cursor_, anchor_);
        const auto from = utf8::ncharByteLength(text.begin(), begin);
        const auto to =
            utf8::ncharByteLength(text.begin(), std::max(cursor_, anchor_));
        text.replace(from, to - from, t);
        cursor_ = anchor_ = begin + utf8::length(t);
    }
    void erase(int offset, unsigned int size) {
        const int from = static_cast<int>(cursor_) + offset;
        if (from < 0) {
            return;
        }
        const auto begin = utf8::ncharByteLength(text.begin(), from);
        const auto end = utf8::ncharByteLength(text.begin(), from + size);
        text.erase(begin, end - begin);
        cursor_ = anchor_ = from;
    }

    size_t lag_;
    size_t cursor_ = 0;
    size_t anchor_ = 0;
    std::deque<State> pending_;
    State told_{};
    std::string known_;
};

void run(Instance *instance) {
    auto group = instance->inputMethodManager().currentGroup();
    group.inputMethodList().clear();
    group.inputMethodList().push_back(InputMethodGroupItem("unikey"));
    group.setDefaultInputMethod("unikey");
    instance->inputMethodManager().setGroup(group);
    auto *unikey = instance->addonManager().addon("unikey", true);
    FCITX_ASSERT(unikey);
    RawConfig config;
    config.setValueByPath("DirectCommit", "True");
    config.setValueByPath("Macro", "False");
    unikey->setConfig(config);
    auto &icm = instance->inputContextManager();

    // Same result as with the preedit, without any preedit.
    for (const std::string keys :
         {"tieengs vieetj|", "nguwowif Vieejt Nam, xin chaof.|",
          "thuowngr thuwowngr|", "tieengs< Vieetj<<n|", "chaof|banj|",
          "chaof< chaof|", "xonb<g rooif <<ooif|", "ab<<<c vieetj  <n|",
          "expect windows google|", "aaa ddd ww|"}) {
        TextField reference(icm, CapabilityFlag::Preedit);
        reference.type(keys);
        FCITX_ASSERT(reference.preedits > 0);
        for (size_t lag : {0, 1, 2, 3}) {
            TextField field(icm, direct, lag);
            field.type(keys);
            FCITX_ASSERT(field.text == reference.text)
                << keys << " lag " << lag << ": " << field.text
                << " != " << reference.text;
            FCITX_ASSERT(field.preedits == 0) << keys;
        }
    }
    {
        // The word is in the client already when the focus leaves.
        TextField field(icm, direct);
        field.type("tieengs");
        FCITX_ASSERT(field.text == "tiếng") << field.text;
    }
    {
        TextField field(icm, direct);
        field.type("xin chaof");
        field.click(3);
        field.type("h");
        FCITX_ASSERT(field.text == "xinh chào") << field.text;
    }
    // A selection is replaced only once, even if it is reported again late.
    for (size_t lag : {0, 1, 2, 3}) {
        for (const auto &[keys, expected] :
             {std::pair<std::string, std::string>{"aas", "0123456789aấ"},
              {"tieengs", "0123456789atiếng"}}) {
            for (const bool backward : {false, true}) {
                TextField field(icm, direct, lag);
                field.text = "0123456789aXYZ";
                field.select(backward ? 14 : 11, backward ? 11 : 14);
                field.catchUp();
                field.type(keys);
                field.catchUp();
                FCITX_ASSERT(field.text == expected)
                    << "lag " << lag << ": " << field.text;
            }
        }
    }
    // A completion selected after the word, and only then a late report.
    for (size_t lag : {0, 1, 2, 3}) {
        TextField field(icm, direct, lag);
        field.type("0123456789 a");
        field.complete("XYZ");
        field.type("as");
        field.catchUp();
        FCITX_ASSERT(field.text == "0123456789 ấ")
            << "lag " << lag << ": " << field.text;
    }
    // BackSpace removes a selected completion, not the word before it.
    for (size_t lag : {0, 1, 2, 3}) {
        TextField field(icm, direct, lag);
        field.type("xin tiee");
        field.complete("ng");
        field.type("<");
        FCITX_ASSERT(field.text == "xin tiê")
            << "lag " << lag << ": " << field.text;
        field.type("ngs");
        field.catchUp();
        FCITX_ASSERT(field.text == "xin tiếng")
            << "lag " << lag << ": " << field.text;
    }
    {
        // A busy client reports the deletion before the new text.
        TextField field(icm, direct, 1);
        field.type("tie");
        field.catchUp();
        field.type("e");
        field.tellOnly("ti");
        usleep(30000);
        field.type("s");
        field.catchUp();
        FCITX_ASSERT(field.text == "tiế") << field.text;
    }
    {
        // The new line is reported late, the next word has started already.
        TextField field(icm, direct, 2);
        field.type("a");
        field.catchUp();
        field.type("|d");
        field.tellOnly("a\n");
        usleep(30000);
        field.type("di");
        field.catchUp();
        FCITX_ASSERT(field.text == "a\nđi") << field.text;
    }
    {
        // An editor that reports each edit in several steps, and only knows
        // about it after the last one.
        TextField field(icm, direct, 2);
        for (const std::string key : {"t", "i", "e"}) {
            const auto before = field.text;
            field.type(key);
            field.catchUp();
            field.tellOnly(before);
            field.catchUp();
        }
        field.type("e");
        field.type("s");
        field.tellOnly("tiê");
        field.tellOnly("ti");
        field.settle();
        FCITX_ASSERT(field.text == "tiế") << field.text;
    }
    // Everything else keeps the preedit.
    for (const auto caps :
         {CapabilityFlags{CapabilityFlag::Preedit},
          direct | CapabilityFlag::Url, direct | CapabilityFlag::Terminal}) {
        TextField field(icm, caps);
        field.type("tieengs ");
        FCITX_ASSERT(field.text == "tiếng ") << field.text;
        FCITX_ASSERT(field.preedits > 0);
    }
}

} // namespace

int main() {
    setupTestingEnvironmentPath(TESTING_BINARY_DIR, {"bin"},
                                {TESTING_BINARY_DIR "/test"});
    char arg0[] = "testdirectcommit";
    char arg1[] = "--disable=all";
    char arg2[] = "--enable=testim,unikey";
    char *argv[] = {arg0, arg1, arg2};
    Instance instance(FCITX_ARRAY_SIZE(argv), argv);
    instance.addonManager().registerDefaultLoader(nullptr);
    instance.eventDispatcher().schedule([&instance]() {
        run(&instance);
        instance.eventDispatcher().detach();
        instance.exit();
    });
    instance.exec();
    return 0;
}
