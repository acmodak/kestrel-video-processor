// SPDX-License-Identifier: GPL-3.0-or-later
// One page failing to draw shows a message instead of blanking the whole UI.
import { Component, type ReactNode } from "react";

export class ErrorBoundary extends Component<{ children: ReactNode; reset?: unknown }, { error: Error | null; reset?: unknown }> {
  state: { error: Error | null; reset?: unknown } = { error: null };

  static getDerivedStateFromError(error: Error) {
    return { error };
  }

  // A new page (reset changes) gets a fresh try.
  static getDerivedStateFromProps(p: { reset?: unknown }, s: { error: Error | null; reset?: unknown }) {
    return p.reset !== s.reset ? { error: null, reset: p.reset } : null;
  }

  render() {
    if (!this.state.error) return this.props.children;
    return (
      <div className="group">
        <h3>This page couldn't be drawn</h3>
        <p className="note">
          {this.state.error.message}. The rest of the UI still works; reload to try again. Please report this with
          the log download (Logs page).
        </p>
      </div>
    );
  }
}
