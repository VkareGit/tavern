// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What Tavern adds to Battle.net's login page in its own view (task 35): two
// small user scripts that each add one <style> element, run in an isolated
// JavaScript world (WebEngineScript.ApplicationWorld, so the page's scripts
// never see them and they never see the page's variables) in the main frame
// only, after the document is parsed.
//
//  - The colour scheme (always on): `color-scheme: dark` on the root, so the
//    page's scrollbar and anything the page leaves to the browser are drawn
//    dark, like the window around it. Measured with Qt WebEngine 6.11
//    offscreen: neither QStyleHints::setColorScheme nor Chromium's
//    --force-dark-mode reaches prefers-color-scheme there, so the page
//    itself is told.
//
//  - The cosmetic style (a setting, on by default): only the page's ground,
//    the family of its running text and its outer chrome. What the rules
//    may touch is fixed here and checked by tests/login:
//      * the page's own background (colour and the Hearthstone artwork
//        behind the form), so Tavern's panel shows through;
//      * the font family of headings, paragraphs, labels and links in the
//        page's light DOM (Battle.net's inputs and buttons are web
//        components with shadow roots, which a page style cannot reach, and
//        the rules name no input, button or form element anyway);
//      * the page's header (the game logo above the form) and its footer
//        (language picker and legal links), which Tavern's panel replaces.
//    Never: an input, a button, a form, a frame, anything's behaviour,
//    visibility of the form, or any script. The selectors are written from
//    an offscreen render of identity.battle.net (2026-11-29): its classes
//    are CSS-module names with a build hash (pageShell,
//    cobrandBackgroundWrapper), so the rules match on the stable part of the
//    name or on the element; when Blizzard changes the page the rules
//    simply stop matching and the page shows as Blizzard draws it. No rule
//    hides `body`, `main` or a class the form could carry, so a page without
//    these selectors is never blank (tests/login loads one).

#include <QString>

namespace tavern::login {

// The id of the style element each script adds; a test looks for them.
inline constexpr const char *colorSchemeStyleId = "tavern-color-scheme";
inline constexpr const char *pageStyleId = "tavern-page-style";

// The CSS of the cosmetic style, with `fontFamily` as the running text's
// family (characters other than letters, digits, spaces and "-" are dropped
// from the name, so it cannot end the rule).
QString pageStyleCss(const QString &fontFamily);
QString colorSchemeCss();

// The user scripts' source: add the style once, and again if the page's own
// scripts replace the <head> (a single-page app may); any error is
// swallowed, so a changed page never sees an exception from Tavern.
QString pageStyleScript(const QString &fontFamily);
QString colorSchemeScript();

} // namespace tavern::login
