# 031. Add HDR lens flare

Status: Planned. Commit `680e678` removed the bloom and lens flare scaffolds.
The ordering below describes the proposed HDR passes before tone mapping.

## Scope

- Detect bright sources in the HDR image before bloom and make their threshold
  and flare intensity configurable.
- Start with screen-space lens ghosts and a halo. Composite the flare after
  bloom and before tone mapping.
- Keep temporal stability and source occlusion in view when choosing the
  bright-source filter.

## Acceptance criteria

- Bright sources in village_street generate a flare at repeatable camera poses.
- Blocking a source with opaque geometry removes its flare contribution.
- Zero flare intensity preserves the scene color.
- Check camera movement, viewport edges and resizing. Record GPU pass time
  at 1920 × 1080.
