// SPDX-License-Identifier: GPL-3.0-or-later
import { Chain, Rail, TopBar, useHashPage } from "./layout/Shell";
import { Monitor } from "./layout/Monitor";
import { ErrorBoundary } from "./ErrorBoundary";
import { PAGES } from "./pages";
import { useStore } from "./store";
import { useTheme } from "./theme";

export function App() {
  const [page, go] = useHashPage();
  const { toastMsg } = useStore();
  // The theme lives here so a change re-renders (and redraws) everything.
  const [theme, setTheme] = useTheme();
  const p = PAGES.find((x) => x.id === page)!;
  return (
    <>
      <TopBar />
      <Chain page={page} go={go} />
      <div className={"shell" + (page === "watch" ? " watching" : "")}>
        <Rail page={page} go={go} />
        <main className="settings">
          <h1>{p.title}</h1>
          {/* A key per page, so each page starts from the current settings. */}
          <div key={page}>
            <ErrorBoundary reset={page}>{p.render({ theme, setTheme })}</ErrorBoundary>
          </div>
        </main>
        <ErrorBoundary reset={page}>
          <Monitor graphs={p.graphs} first={p.first?.()} beside={p.beside?.()} />
        </ErrorBoundary>
      </div>
      <div className={"toast" + (toastMsg ? " show" : "")} role="status" aria-live="polite">{toastMsg}</div>
    </>
  );
}
