# roblox-files

<img src="demo.png" width=800></img>

C++ library for dealing with Roblox files (rbxl, rbxm, rbxlx, rbxmx).

## Loading large places

`rbxl::loadBuffer(data, size, options)` takes a `rbxl::LoadOptions`:

- `parallelFor`: a loop over your own threads. The binary codec decompresses
  and decodes on it, in bounded batches. The library starts no threads itself.
- `progress`: told how far the load is, on the calling thread. Returning
  `false` stops the load with `ErrorCode::Stopped`. Parsing an XML document's
  markup is one step that it cannot interrupt.

Neither changes the result or the error a broken file gives.

`rbxl::loadBufferColumns` gives a `rbxl::ColumnDom`, which keeps binary property
values packed until `takeProperties(id, row)` asks for one instance's. Use it
to convert a place to your own form: a `Dom` spends `sizeof(Variant)` on every
value, gigabytes for a place with tens of millions.

```cpp
auto file = rbxl::loadBufferColumns(bytes.data(), bytes.size(), options);
std::vector<std::pair<rbxl::NameId, rbxl::Variant>> row;
for (rbxl::InstanceId id = 0; id < file.value().dom().instanceCount(); ++id) {
    file.value().takeProperties(id, row);   // each instance once
}
```

## Downloading meshes and textures

A place keeps only asset ids for the meshes its parts draw. `rbxl
download-assets` fetches them and saves Roblox's raw responses, left
undecoded, in one folder:

- `<asset id>.mesh`: the mesh of a MeshPart or SpecialMesh (`MeshId` or
  `MeshContent`), as a Roblox mesh file.
- `<asset id>.rbxm`: a union's baked mesh (named by its `AssetId` or
  `Content`), a `PartOperationAsset` whose `MeshData` holds the union's CSGMDL
  mesh.
- `<asset id>.png` or `.jpg`: an image a surface draws: a MeshPart's
  `TextureID`, every `SurfaceAppearance` map, a SpecialMesh's `TextureId`, a
  Decal's, Texture's, ParticleEmitter's, Beam's or Trail's `Texture`, and an
  ImageLabel's or ImageButton's `Image`, each also in its `...Content`
  spelling.
- `<asset id>.physics`: that union's `PhysicalConfigData` from the place, so
  the same union in a place that has lost its `AssetId` can be matched by
  those bytes.

```
ROBLOSECURITY=<your .ROBLOSECURITY cookie> rbxl download-assets place.rbxl assets/
```

The cookie is sent only to `assetdelivery.roblox.com`. Existing files are kept
unless `--force` is given. Unions with no `AssetId` are counted and skipped.
The command is built only when CMake finds libcurl.
