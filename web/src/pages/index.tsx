// SPDX-License-Identifier: GPL-3.0-or-later
// Every page, grouped as the rail shows them. The Picture pages follow the
// signal, in the order and with the names of the chain at the top.
import type { ReactNode } from "react";
import type { Graphs } from "../layout/Monitor";
import type { ThemeChoice } from "../theme";
import { Calibration } from "./Calibration";
import { Compare } from "./Compare";
import { Debug } from "./Debug";
import { Geometry } from "./Geometry";
import { Input, SignalFacts } from "./Inputs";
import { Logs } from "./Logs";
import { Patterns } from "./Patterns";
import { Audio, Display, Motion, Tone } from "./Picture";
import { Profiles } from "./Profiles";
import { Projector } from "./Projector";
import { Room } from "./Room";
import { Security } from "./Security";
import { Shape, ShapeFollowers, ShapePreview } from "./Shape";
import { Shares } from "./Shares";
import { FrameFacts, Status } from "./Status";
import { Subtitles } from "./Subtitles";
import { System } from "./System";
import { Watch } from "./Watch";

export interface Frame { theme: ThemeChoice; setTheme: (c: ThemeChoice) => void }

export interface Page {
  id: string;
  title: string;
  section: string;
  render: (f: Frame) => ReactNode;
  graphs?: Graphs; // beside the page, under the picture; none unless named
  first?: () => ReactNode; // beside the page, above the picture
  beside?: () => ReactNode; // beside the page, under the picture
}

export const PAGES: Page[] = [
  { id: "watch", title: "Watch", section: "", render: () => <Watch />, beside: () => <Compare /> },

  { id: "input", title: "Input", section: "Picture", render: () => <Input />, beside: () => <SignalFacts /> },
  { id: "tone", title: "Tone mapping", section: "Picture", render: () => <Tone />, graphs: "curve" },
  { id: "shape", title: "Shape", section: "Picture", render: () => <Shape />,
    first: () => <div className="wide-only"><ShapePreview /></div>, beside: () => <ShapeFollowers /> },
  { id: "motion", title: "Motion", section: "Picture", render: () => <Motion />, beside: () => <FrameFacts /> },
  { id: "geometry", title: "Geometry", section: "Picture", render: () => <Geometry /> },
  { id: "display", title: "Display", section: "Picture", render: () => <Display />, graphs: "waveform" },

  { id: "projector", title: "Projector", section: "Set-up", render: () => <Projector /> },
  { id: "room", title: "Room", section: "Set-up", render: () => <Room /> },
  { id: "audio", title: "Audio", section: "Set-up", render: () => <Audio /> },
  { id: "subs", title: "Subtitles", section: "Set-up", render: () => <Subtitles /> },
  { id: "shares", title: "Network shares", section: "Set-up", render: () => <Shares /> },
  { id: "patterns", title: "Patterns", section: "Set-up", render: () => <Patterns />, graphs: "waveform" },
  { id: "cal", title: "Calibration", section: "Set-up", render: () => <Calibration />, graphs: "waveform" },

  { id: "status", title: "Status", section: "System", render: () => <Status /> },
  { id: "profiles", title: "Profiles & backups", section: "System", render: () => <Profiles /> },
  { id: "security", title: "Security", section: "System", render: () => <Security /> },
  { id: "system", title: "Services", section: "System", render: (f) => <System {...f} /> },
  { id: "logs", title: "Logs", section: "System", render: () => <Logs /> },
  { id: "debug", title: "Debug", section: "System", render: () => <Debug /> },
];
