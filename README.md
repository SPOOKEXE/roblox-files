# roblox-files

<img src="demo.png" width=800></img>

C++ library for dealing with Roblox files (rbxl, rbxm, rbxlx, rbxmx).

## Downloading meshes and textures

A place keeps only asset ids for the meshes its parts draw. `rbxl
download-assets` fetches them and saves Roblox's raw responses, left
undecoded, in one folder:

- `<asset id>.mesh`: the mesh of a MeshPart (`MeshId` or `MeshContent`) or a
  SpecialMesh, as a Roblox mesh file.
- `<asset id>.rbxm`: a union's baked mesh, a `PartOperationAsset` whose
  `MeshData` holds the union's CSGMDL mesh.
- `<asset id>.png` or `.jpg`: an image a surface draws: a MeshPart's
  `TextureID`, every `SurfaceAppearance` map, a SpecialMesh's `TextureId`, a
  Decal's or Texture's `Texture`, each also in its `...Content` spelling.
- `<asset id>.physics`: that union's `PhysicalConfigData` from the place, so
  the same union in a place that has lost its `AssetId` can be matched by
  those bytes.

```
ROBLOSECURITY=<your .ROBLOSECURITY cookie> rbxl download-assets place.rbxl assets/
```

The cookie is sent only to `assetdelivery.roblox.com`. Existing files are kept
unless `--force` is given. Unions with no `AssetId` are counted and skipped.
The command is built only when CMake finds libcurl.
