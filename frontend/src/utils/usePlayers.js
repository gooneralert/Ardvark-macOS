import { useEffect, useState } from "react";
import { listPlayers } from "./backend";

const refresh = 5000;

export function usePlayers(active, interval = refresh) {
    const [players, setPlayers] = useState([]);

    useEffect(() => {
        if (!active) return;
        let stopped = false;
        const load = () =>
            listPlayers()
                .then(
                    (list) =>
                        !stopped &&
                        Array.isArray(list) &&
                        setPlayers(
                            list.map((player) => ({
                                username: player.username,
                                displayName: player.displayName || "",
                                userId: player.userId,
                                headshot: player.headshot || "",
                            })),
                        ),
                )
                .catch(() => {});
        load();
        const timer = setInterval(load, interval);
        return () => {
            stopped = true;
            clearInterval(timer);
        };
    }, [active, interval]);

    return players;
}
