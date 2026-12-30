const banned = /[<\\@`]|url\(|image-set\(|expression\(|javascript:|-moz-binding|behavior:|\/\*|\*\//i;
const previewScope = "[data-theme-preview] *";

const escapeAttr = (value) => String(value ?? "").replace(/\\/g, "\\\\").replace(/"/g, '\\"');

export function sanitizeThemeCss(rules) {
    if (!Array.isArray(rules)) return [];
    return rules.filter((rule) => {
        if (typeof rule !== "string") return false;
        const text = rule.trim();
        if (!text || text.length > 4096 || /[^\x20-\x7E]/.test(text)) return false;
        if (banned.test(text)) return false;
        if (!text.endsWith("}")) return false;
        if ((text.match(/\{/g) ?? []).length !== 1 || (text.match(/\}/g) ?? []).length !== 1) return false;
        const open = text.indexOf("{");
        const close = text.lastIndexOf("}");
        if (close !== text.length - 1) return false;
        const selector = text.slice(0, open).trim();
        const body = text.slice(open + 1, close).trim();
        return Boolean(selector && body) && !selector.includes(";");
    });
}

function splitSelectors(text) {
    const parts = [];
    let depth = 0;
    let quote = "";
    let start = 0;
    for (let index = 0; index < text.length; index += 1) {
        const character = text[index];
        if (quote) {
            if (character === "\\") index += 1;
            else if (character === quote) quote = "";
            continue;
        }
        if (character === '"' || character === "'") {
            quote = character;
        } else if (character === "(" || character === "[") {
            depth += 1;
        } else if (character === ")" || character === "]") {
            depth = Math.max(0, depth - 1);
        } else if (character === "," && depth === 0) {
            parts.push(text.slice(start, index));
            start = index + 1;
        }
    }
    parts.push(text.slice(start));
    return parts.map((part) => part.trim()).filter(Boolean);
}

function splitPseudoElement(selector) {
    const match = /(::[a-zA-Z-]+(?:\([^)]*\))?|:(?:before|after|first-line|first-letter))\s*$/.exec(selector);
    if (!match) return [selector.trim(), ""];
    return [selector.slice(0, match.index).trim(), match[1]];
}

function scopeSelector(selector, root, active) {
    if (selector === ":scope") return root;
    const [rawBase, pseudo] = splitPseudoElement(selector);
    let base;
    if (rawBase === ":scope") base = root;
    else if (rawBase.startsWith(":scope")) base = `${root}${rawBase.slice(6)}`;
    else base = `${root} ${rawBase}`;
    if (active) base += `:not(${previewScope})`;
    return `${base}${pseudo}`;
}

export function buildThemeCss(rules, { id, mode = "active" } = {}) {
    const clean = sanitizeThemeCss(rules);
    if (!clean.length) return "";
    const value = escapeAttr(id);
    const active = mode === "active";
    const root = active ? `html[data-theme-active="${value}"]` : `[data-theme-preview="${value}"]`;
    const output = [];
    for (const rule of clean) {
        const open = rule.indexOf("{");
        const close = rule.lastIndexOf("}");
        const selectorText = rule.slice(0, open).trim();
        const body = rule.slice(open + 1, close).trim();
        const selectors = splitSelectors(selectorText).map((selector) => scopeSelector(selector, root, active));
        if (selectors.length) output.push(`${selectors.join(", ")} { ${body} }`);
    }
    return output.join("\n");
}

export function applyThemeCss(source, identifier) {
    if (typeof document === "undefined") return;
    const rules = Array.isArray(source) ? source : source?.components?.css;
    const root = document.documentElement;
    document.querySelectorAll("style[data-active-theme-css]").forEach((node) => node.remove());
    const css = buildThemeCss(rules, { id: identifier, mode: "active" });
    if (!css) {
        delete root.dataset.themeActive;
        return;
    }
    root.dataset.themeActive = String(identifier ?? "");
    const style = document.createElement("style");
    style.dataset.activeThemeCss = "";
    style.textContent = css;
    document.head.appendChild(style);
}
