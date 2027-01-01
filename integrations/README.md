# Integrations

Set-up, entities, programming and examples: **[docs/integrations.md](../docs/integrations.md)**.
The protocol underneath, for any other control system: [docs/automation.md](../docs/automation.md).

| Folder | What it is |
|---|---|
| [`control4/`](control4) | Control4 driver. `python3 integrations/control4/build.py .` makes `kestrel.c4z` for Composer Pro. Not yet tried on a real controller: reports are welcome. |
| [`home_assistant/`](home_assistant) | Tests of the Home Assistant integration. The integration itself is in [`custom_components/kestrel`](../custom_components/kestrel), where HACS looks for it. |
