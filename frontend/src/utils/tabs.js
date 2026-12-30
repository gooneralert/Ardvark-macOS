import { IconUser, IconUsers, IconEye, IconCrosshair, IconSettings, IconWorldMap, IconInfoCircle, IconGhost, IconFish } from "@tabler/icons-react";

const divider = true;

// Must match the place id in backend/src/exps/external/src/features/games/phantomforces/game.cpp.
export const PHANTOM_FORCES_PLACE = 292439477;

// Must match the place id in backend/src/exps/external/src/features/games/fisch/util.cpp.
export const FISCH_PLACE = 16732694052;

export const withoutDividers = (tabs) => tabs.filter((tab) => !tab.divider);
export const tabAvailable = (tab, placeId) => !tab.placeId || tab.placeId === placeId;

export const externalTabs = [
    { id: "nav-player", icon: IconUser, tooltip: "Player" },
    { id: "nav-visual", icon: IconEye, tooltip: "Visual" },
    { id: "nav-combat", icon: IconCrosshair, tooltip: "Combat" },
    { id: "nav-pf", icon: IconGhost, tooltip: "Phantom Forces", placeId: PHANTOM_FORCES_PLACE },
    { id: "nav-fisch", icon: IconFish, tooltip: "Fisch", placeId: FISCH_PLACE },
    { id: "nav-server", icon: IconUsers, tooltip: "Server List" },
];

export const globalTabs = [
    { id: "nav-explorer", icon: IconWorldMap, tooltip: "Explorer", standalone: true },
    { divider },
    { id: "nav-settings", icon: IconSettings, tooltip: "Settings", editable: false },
    { id: "nav-info", icon: IconInfoCircle, tooltip: "Info", editable: false },
];
