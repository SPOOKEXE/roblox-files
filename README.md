# roblox-files

<img src="demo.png" width=800></img>

C++ library for dealing with Roblox files (rbxl, rbxm, rbxlx, rbxmx).

## Downloading union meshes

A union saved by Roblox Studio usually keeps its mesh on Roblox's servers and
only an `AssetId` in the place. `rbxl download-unions` fetches each one and
saves Roblox's raw response as `<asset id>.rbxm`: a `PartOperationAsset` whose
`MeshData` holds the union's CSGMDL mesh, left undecoded.

```
ROBLOSECURITY=<your .ROBLOSECURITY cookie> rbxl download-unions place.rbxl unions/
```

The cookie is sent only to `assetdelivery.roblox.com`. Existing files are kept
unless `--force` is given. Unions with no `AssetId` are counted and skipped.
The command is built only when CMake finds libcurl.
