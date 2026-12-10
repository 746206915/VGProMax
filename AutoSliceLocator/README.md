# AutoSliceLocator

`AutoSliceLocator.dll` is an optional algorithm-library project for automatic slice location. It is registered in `VGProMax.slnx` and has a project reference to `VolumeSlice`. The VGProMax application does not reference it, so this module does not become an application build or startup requirement.

The project currently provides only its version and status-string exports. The location algorithm and its input/output contract have not been implemented. The existing AutoSlice experiments depend on project-specific data assumptions and Python model runtimes, so they are not included as a deployable C++ implementation.

Build the module with Visual Studio or MSBuild:

```bat
msbuild AutoSliceLocator\AutoSliceLocator.vcxproj /p:Configuration=Release /p:Platform=x64
```

The DLL and import library use the repository's shared `x64` output directory.
