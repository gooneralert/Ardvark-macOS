import { useEffect, useRef, useState } from "react";
import { listPlayers } from "../utils/backend";
import { useSetting } from "../utils/layoutStore";
import "./PlayerFeed.css";

const pollMs = 1500;
const lifetimeMs = 4000;
const leaveMs = 240;
const maxToasts = 6;

let nextToastId = 0;

const nameOf = (player) => player.displayName || player.username || "?";

export function PlayerFeed() {
    const enabled = useSetting("playerFeed", false);
    return enabled ? <PlayerFeedToasts /> : null;
}

function PlayerFeedToasts() {
    const [toasts, setToasts] = useState([]);
    const ids = useRef([]);

    useEffect(() => {
        let stopped = false;
        let timer = null;
        let started = false;
        let online = false;
        let known = new Map();
        const timers = new Map();

        const removeToast = (id) => {
            const entry = timers.get(id);
            if (entry) {
                clearTimeout(entry.leave);
                clearTimeout(entry.remove);
                timers.delete(id);
            }
            ids.current = ids.current.filter((value) => value !== id);
            setToasts((list) => list.filter((toast) => toast.id !== id));
        };

        const addToast = (text) => {
            const id = ++nextToastId;
            if (ids.current.length >= maxToasts) removeToast(ids.current[0]);
            ids.current = [...ids.current, id];
            setToasts((list) => [...list, { id, text, leaving: false }]);

            const entry = {};
            entry.leave = setTimeout(() => {
                if (stopped) return;
                setToasts((list) => list.map((toast) => (toast.id === id ? { ...toast, leaving: true } : toast)));
                entry.remove = setTimeout(() => {
                    if (!stopped) removeToast(id);
                }, leaveMs);
            }, lifetimeMs);
            timers.set(id, entry);
        };

        const observe = (list) => {
            const roster = new Map();
            for (const player of list) {
                if (!player || typeof player !== "object") continue;
                const id = player.userId;
                if (id === undefined || id === null) continue;
                roster.set(String(id), nameOf(player));
            }

            if (!started) {
                started = true;
                online = true;
                known = roster;
                return;
            }

            if (!online) {
                online = true;
                known = roster;
                addToast("You reconnected to the game");
                return;
            }

            const joined = [];
            const left = [];
            for (const [id, name] of roster) {
                if (!known.has(id)) joined.push({ order: Number(id) || 0, name });
            }
            for (const [id, name] of known) {
                if (!roster.has(id)) left.push({ order: Number(id) || 0, name });
            }
            joined.sort((a, b) => a.order - b.order);
            left.sort((a, b) => a.order - b.order);

            for (const player of joined) addToast(`${player.name} joined`);
            for (const player of left) addToast(`${player.name} left`);
            known = roster;
        };

        const poll = () => {
            listPlayers()
                .then((list) => {
                    if (stopped || !Array.isArray(list)) {
                        if (!stopped) online = false;
                        return;
                    }
                    observe(list);
                })
                .catch(() => {
                    if (!stopped) online = false;
                })
                .finally(() => {
                    if (!stopped) timer = setTimeout(poll, pollMs);
                });
        };

        poll();

        return () => {
            stopped = true;
            clearTimeout(timer);
            for (const entry of timers.values()) {
                clearTimeout(entry.leave);
                clearTimeout(entry.remove);
            }
            timers.clear();
            ids.current = [];
            setToasts([]);
        };
    }, []);

    return (
        <div className="pointer-events-none flex w-full flex-col items-end">
            {toasts.map((toast) => (
                <div key={toast.id} className={`player-feed-slot ${toast.leaving ? "player-feed-slot-out" : ""}`}>
                    <div className={`min-h-0 ${toast.leaving ? "overflow-hidden" : ""}`}>
                        <div className="pb-1.5">
                            <div
                                className={`flex max-w-full items-center gap-2 rounded-xl border-2 border-stroke bg-toolbar px-3 py-1.5 text-xs font-medium text-text-white shadow-[0_6px_16px_rgba(0,0,0,0.4)] ${
                                    toast.leaving ? "player-feed-toast-out" : "player-feed-toast-in"
                                }`}
                            >
                                <span className="size-1.5 shrink-0 rounded-full bg-accent-stroke" />
                                <span className="min-w-0 truncate">{toast.text}</span>
                            </div>
                        </div>
                    </div>
                </div>
            ))}
        </div>
    );
}
