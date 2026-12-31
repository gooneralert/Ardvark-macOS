import { useEffect, useState } from "react";
import { pfmodsState } from "./backend";

// Polls /pfmods/state while the caller is mounted, for the Phantom Forces
// loading bar. Failures (no game attached, backend busy) hide the bar.
export function usePFModsStatus(active = true, interval = 200) {
    const [status, setStatus] = useState(null);
    useEffect(() => {
        if (!active) return;
        let stopped = false;
        let busy = false;
        const load = async () => {
            if (busy) return;
            busy = true;
            try {
                const next = await pfmodsState();
                if (!stopped) setStatus(next);
            } catch {
                if (!stopped) setStatus(null);
            } finally {
                busy = false;
            }
        };
        load();
        const timer = setInterval(load, interval);
        return () => {
            stopped = true;
            clearInterval(timer);
        };
    }, [active, interval]);
    return active ? status : null;
}
