import { features } from "./features";

const flatten = (sections) =>
    sections.flatMap((section) => [section, ...(section.alt ? [section.alt] : []), ...flatten(section.sections ?? section.children ?? [])]);

const items = Object.values(features).flatMap((feature) => flatten(feature.columns.flat()));
const byId = new Map(items.map((item) => [item.id, item]));

export const bindLabels = {};
const bindConflicts = {};

const groupOf = (item) => {
    const group = [].concat(item?.api ?? [])[0];
    return typeof group === "string" && group ? group : null;
};

for (const item of items) {
    const group = groupOf(item);
    if (group && item.label) bindLabels[group] ??= item.label;
}

for (const item of items) {
    const group = groupOf(item);
    if (!group) continue;
    for (const id of item.conflicts ?? []) {
        const otherGroup = groupOf(byId.get(id));
        if (!otherGroup || otherGroup === group) continue;
        (bindConflicts[group] ??= new Set()).add(otherGroup);
        (bindConflicts[otherGroup] ??= new Set()).add(group);
    }
}

export const normalizeBind = (value) =>
    typeof value === "string" && value.trim()
        ? value.split("+").map((part) => part.trim().toLowerCase()).sort().join("+")
        : null;

export const bindUsers = (group, value, binds) => {
    const key = normalizeBind(value);
    if (!key) return [];
    return Object.entries(binds ?? {})
        .filter(([other, bound]) => other !== group && bindLabels[other] && normalizeBind(bound) === key)
        .map(([other]) => other);
};

export const conflictsWith = (group, other) => bindConflicts[group]?.has(other) ?? false;

export const labelList = (groups) => groups.map((group) => bindLabels[group]).join(", ");
