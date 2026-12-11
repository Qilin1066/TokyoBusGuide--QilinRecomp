# Third-party code in the host layer

The picture's SMAA and FSR 1 passes (`src/post.cpp`) are built from two MIT-licensed projects. Their files are not
copied into the repository: `host/host.cmake` downloads each, pinned by commit and checked by SHA-256, into the build's
`third_party/` folder when CMake configures, licence texts included. The player kit carries those licence texts in
every download's `LICENSES` folder.

| Project | Licence | What the port takes |
|---|---|---|
| [SMAA](https://github.com/iryoku/smaa) (Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez), commit `71c806a838bdd7d517df19192a20f0c61b3ca29d` | MIT (`LICENSE.txt`) | `SMAA.hlsl`, compiled with `src/smaa/smaa.glsl` into `src/smaa/smaa_spirv.inc` (`tools/smaa_spirv.sh`); its tables `Textures/AreaTex.h` and `Textures/SearchTex.h`, compiled into the program |
| [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (Advanced Micro Devices, Inc.), commit `a21ffb8f6c13233ba336352bdff293894c706575` | MIT (`license.txt`) | `ffx-fsr/ffx_a.h` and `ffx-fsr/ffx_fsr1.h`, compiled with `src/fsr/fsr.comp` into `src/fsr/fsr_spirv.inc` (`tools/fsr_spirv.sh`) and, for the CPU, into `src/fsr/fsr_constants.cpp` |

The pinned files and their SHA-256:

```
4db53d92ef0b45661f8450303589ffabce93c352cae4282a6f32dd2b80efbeb9  smaa/SMAA.hlsl
1933bf43ce86ba71f7ed5f0fa94b148610c634dc3395b9bc67a817d51ee73af2  smaa/AreaTex.h
1fac315ab5f87b60083c9b8387af17f056204d3d1bf21500f2acc5b3e8c1a37a  smaa/SearchTex.h
2b848b67ba50ac40b53e11cf1ccdaee2a190ca83b4652cba695a5f1ce81f52ae  smaa/LICENSE.txt
f60e2722fcd13989523b9164d776ab382b3692791767f3bf8bb19967f763f3fb  fsr1/ffx_a.h
93c3922362ea7fc99cbcc698ca30c98de4f8c246d1fbb0b09e015ddef38ce3a5  fsr1/ffx_fsr1.h
db089274ce766da70f5b7d791029c3486f9f9e27c8c79c652689603d3192e802  fsr1/LICENSE.txt
```
