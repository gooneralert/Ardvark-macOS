import { useEffect, useState } from "react";
import { IconRefresh, IconSearch, IconUser, IconX } from "@tabler/icons-react";
import { listPlayers, teleportToPlayer } from "../utils/backend";
import { notify } from "../utils/notifications";
import { Button } from "./Button";

const sameName = (a, b) => String(a ?? "").toLowerCase() === String(b ?? "").toLowerCase();
const refresh = 2000;
const sorts = [
    { value: "name", label: "name" },
    { value: "distance", label: "distance" },
];

function sortPlayers(players, query, sort) {
    const rows = players
        .map((player, index) => ({ player, index }))
        .filter(({ player }) => {
            if (!query) return true;
            return (
                String(player.username).toLowerCase().includes(query) ||
                String(player.displayName).toLowerCase().includes(query)
            );
        });

    rows.sort((a, b) => {
        if (sort === "distance") {
            const da = a.player.distance;
            const db = b.player.distance;
            const aKnown = typeof da === "number";
            const bKnown = typeof db === "number";
            if (aKnown && bKnown && da !== db) return da - db;
            if (aKnown !== bKnown) return aKnown ? -1 : 1;
            return a.index - b.index;
        }

        const na = String(a.player.displayName || a.player.username).toLowerCase();
        const nb = String(b.player.displayName || b.player.username).toLowerCase();
        const order = na.localeCompare(nb);
        return order !== 0 ? order : a.index - b.index;
    });

    return rows.map(({ player }) => player);
}

export function ServerList({ values = {}, onValueChange }) {
    const [players, setPlayers] = useState([]);
    const [loading, setLoading] = useState(true);
    const [failed, setFailed] = useState(false);
    const [pending, setPending] = useState("");
    const [reload, setReload] = useState(0);
    const [search, setSearch] = useState("");
    const [sort, setSort] = useState("name");

    const spectating = Boolean(values["nav-visual.spectate"]);
    const spectateName = values["nav-visual.spectatePlayer"] || "";

    useEffect(() => {
        let stopped = false;
        const load = () =>
            listPlayers()
                .then((list) => {
                    if (stopped) return;
                    setFailed(false);
                    setLoading(false);
                    setPlayers(
                        Array.isArray(list)
                            ? list.map((player) => ({
                                  username: player.username,
                                  displayName: player.displayName || "",
                                  userId: player.userId,
                                  headshot: player.headshot || "",
                                  distance:
                                      typeof player.distance === "number" && Number.isFinite(player.distance)
                                          ? player.distance
                                          : null,
                              }))
                            : [],
                    );
                })
                .catch(() => {
                    if (stopped) return;
                    setLoading(false);
                    setFailed(true);
                });
        load();
        const timer = setInterval(load, refresh);
        return () => {
            stopped = true;
            clearInterval(timer);
        };
    }, [reload]);

    const spectate = (player) => {
        if (spectating && sameName(spectateName, player.username)) {
            onValueChange?.("nav-visual.spectate", false);
        } else {
            onValueChange?.("nav-visual.spectatePlayer", player.username);
            onValueChange?.("nav-visual.spectate", true);
        }
    };

    const stopSpectate = () => onValueChange?.("nav-visual.spectate", false);

    const teleport = async (player) => {
        if (pending) return;
        setPending(player.username);
        try {
            await teleportToPlayer(player.username);
            notify({ title: "teleported", message: `teleported to ${player.username}` });
        } catch (error) {
            notify({
                title: "teleport failed",
                message: error instanceof Error ? error.message : String(error),
                error,
            });
        } finally {
            setPending("");
        }
    };

    const query = search.trim().toLowerCase();
    const visible = sortPlayers(players, query, sort);

    return (
        <div className="scroll-fade flex min-h-0 flex-1 flex-col gap-2 overflow-y-auto px-2.5 pb-2.5 pt-2 scrollbar-none [&::-webkit-scrollbar]:hidden">
            <div className="flex items-center justify-between gap-2 px-1">
                <div className="flex min-w-0 flex-col">
                    <span className="truncate text-xs font-medium text-text-white">
                        {spectating && spectateName ? `spectating ${spectateName}` : "server players"}
                    </span>
                    <span className="text-[0.625rem] text-text-white/50">
                        {failed
                            ? "could not load players"
                            : loading
                              ? "loading players..."
                              : query
                                ? `${visible.length} of ${players.length} ${players.length === 1 ? "player" : "players"} shown`
                                : `${players.length} ${players.length === 1 ? "player" : "players"} in this server`}
                    </span>
                </div>
                <div className="flex shrink-0 items-center gap-1.5">
                    {spectating && (
                        <Button variant="secondary" className="h-7 px-2.5" onClick={stopSpectate}>
                            unspectate
                        </Button>
                    )}
                    <Button
                        variant="secondary"
                        className="size-7 p-0!"
                        aria-label="refresh player list"
                        onClick={() => {
                            setFailed(false);
                            setLoading(true);
                            setReload((value) => value + 1);
                        }}
                    >
                        <IconRefresh strokeWidth={2} className="size-3.5" />
                    </Button>
                </div>
            </div>

            <div className="flex items-center gap-1.5 px-1">
                <div className="flex h-8 min-w-0 flex-1 items-center gap-2 rounded-lg border-2 border-stroke bg-toolbar px-2">
                    <IconSearch className="size-3.5 shrink-0 text-text-white/45" />
                    <input
                        value={search}
                        onChange={(event) => setSearch(event.target.value)}
                        placeholder="search players..."
                        spellCheck={false}
                        autoComplete="off"
                        className="min-w-0 flex-1 bg-transparent text-xs text-text-white outline-none placeholder:text-text-white/40"
                    />
                    {search && (
                        <button
                            type="button"
                            aria-label="clear search"
                            onClick={() => setSearch("")}
                            className="shrink-0 cursor-pointer rounded p-0.5 text-text-white/50 transition-colors hover:bg-hover hover:text-text-white"
                        >
                            <IconX className="size-3.5" />
                        </button>
                    )}
                </div>
                <div className="flex shrink-0 items-center gap-0.5 rounded-lg border-2 border-stroke bg-toolbar p-0.5">
                    {sorts.map((option) => {
                        const active = sort === option.value;
                        return (
                            <button
                                key={option.value}
                                type="button"
                                data-solid
                                aria-pressed={active}
                                onClick={() => setSort(option.value)}
                                className={`h-6 cursor-pointer rounded-md px-1.5 text-[0.625rem] leading-none transition-colors ${
                                    active
                                        ? "border border-button-stroke bg-button text-text-black"
                                        : "border border-transparent text-text-white/60 hover:bg-hover hover:text-text-white"
                                }`}
                            >
                                {option.label}
                            </button>
                        );
                    })}
                </div>
            </div>

            {!loading && !failed && players.length === 0 ? (
                <div className="flex min-h-40 flex-col items-center justify-center gap-2 rounded-xl border-2 border-dashed border-stroke/70 p-4 text-center">
                    <IconUser strokeWidth={1.5} className="size-7 text-text-white/35" />
                    <span className="text-xs text-text-white/60">no players found</span>
                    <span className="text-[0.625rem] text-text-white/35">join a game to see the server list</span>
                </div>
            ) : !loading && !failed && visible.length === 0 ? (
                <div className="flex min-h-24 flex-col items-center justify-center gap-1 rounded-xl border-2 border-dashed border-stroke/70 p-4 text-center">
                    <span className="text-xs text-text-white/60">no players match</span>
                    <span className="text-[0.625rem] text-text-white/35">try a different search</span>
                </div>
            ) : (
                <div className="flex min-w-0 flex-col gap-1.5">
                    {visible.map((player) => {
                        const active = spectating && sameName(spectateName, player.username);
                        const busy = pending === player.username;
                        const showDisplay = player.displayName && player.displayName !== player.username;
                        return (
                            <div
                                key={`${player.userId ?? ""}:${player.username}`}
                                className={`flex items-center gap-2.5 rounded-xl border-2 p-2 transition-colors ${
                                    active ? "border-accent-stroke bg-hover" : "border-stroke/70"
                                }`}
                            >
                                {player.headshot ? (
                                    <img
                                        src={player.headshot}
                                        alt=""
                                        draggable={false}
                                        className="size-8 shrink-0 rounded-full bg-hover object-cover"
                                    />
                                ) : (
                                    <div className="grid size-8 shrink-0 place-items-center rounded-full bg-hover text-text-white/50">
                                        <IconUser strokeWidth={2} className="size-4" />
                                    </div>
                                )}
                                <div className="flex min-w-0 flex-1 flex-col">
                                    <span className="truncate text-xs font-medium text-text-white">{player.username}</span>
                                    {showDisplay && (
                                        <span className="truncate text-[0.625rem] text-text-white/50">{player.displayName}</span>
                                    )}
                                    {player.distance !== null && (
                                        <span className="truncate text-[0.625rem] text-text-white/40">
                                            {Math.round(player.distance)} studs
                                        </span>
                                    )}
                                </div>
                                <div className="flex shrink-0 items-center gap-1.5">
                                    <Button
                                        variant={active ? "secondary" : "primary"}
                                        className="h-7 px-2.5"
                                        onClick={() => spectate(player)}
                                    >
                                        {active ? "unspectate" : "spectate"}
                                    </Button>
                                    <Button
                                        variant="secondary"
                                        className="h-7 px-2.5"
                                        disabled={Boolean(pending)}
                                        onClick={() => teleport(player)}
                                    >
                                        {busy ? "..." : "teleport"}
                                    </Button>
                                </div>
                            </div>
                        );
                    })}
                </div>
            )}
        </div>
    );
}
