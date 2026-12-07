// SPDX-License-Identifier: GPL-3.0-or-later
import { Chain, Rail, TopBar, useHashPage } from "./layout/Shell";
import { Monitor } from "./layout/Monitor";
import { PAGES } from "./pages";
import { useStore } from "./store";

export function App() {
  const [page, go] = useHashPage();
  const { toastMsg } = useStore();
  const p = PAGES.find((x) => x.id === page)!;
  return (
    <>
      <TopBar />
      <Chain page={page} go={go} />
      <div className="shell">
        <Rail page={page} go={go} />
        <main className="settings">
          <h1>{p.title}</h1>
          {/* A key per page, so each page starts from the current settings. */}
          <div key={page}>{p.render()}</div>
        </main>
        <Monitor />
      </div>
      <div className={"toast" + (toastMsg ? " show" : "")} role="status" aria-live="polite">{toastMsg}</div>
    </>
  );
}
