# services/: worker-thread services above the engine (plan §3): store (atomic saves, bundle, autosave), library
# (sample files, decoding, the sample pool), interop, universal (UNIVERSAL PROJECT LOADING: other apps' projects,
# universal/README.md), analysis (AUDIO INPUT BPM, the AUDIO IN sync's beat tracker).
# May include base, hal, model, params, edit, dsp.
app_module(services
    SOURCES
        analysis/BeatTracker.cpp
        analysis/BpmDetector.cpp
        store/AtomicWriter.cpp
        store/Autosave.cpp
        store/Bundle.cpp
        store/Cbor.cpp
        store/JsonDump.cpp
        store/Resume.cpp
        library/AudioFile.cpp
        library/CompressedAudio.cpp
        library/Decoder.cpp
        library/FileOps.cpp
        library/Hash.cpp
        library/Locations.cpp
        library/PreviewService.cpp
        library/Resampler.cpp
        library/SampleLibrary.cpp
        library/SamplePool.cpp
        library/TrackSamples.cpp
        library/Workers.cpp
        interop/sp16/Exporter.cpp
        interop/sp16/Importer.cpp
        interop/sp16/MigrationReport.cpp
        interop/sp16/PrjBundle.cpp
        interop/sp16/ProjectSidecar.cpp
        interop/sp16/PropDesc.cpp
        interop/sp16/StepMatrix.cpp
        interop/sp16/StockDisk.cpp
        interop/sp16/StockPackage.cpp
        interop/sp16/StockZip.cpp
        interop/sp16/StockIR.cpp
        interop/sp16/ValueTreeCodec.cpp
        universal/Adapter.cpp
        universal/Detect.cpp
        universal/Sources.cpp
        universal/Universal.cpp
        universal/sources/Freesp16.cpp
        universal/sources/Freesp16Family.cpp
        universal/sources/LiveSp16.cpp
        universal/sp16app/TristanSidecar.cpp
    DEPS app::base app::dsp app::model app::params app::edit
    LIBS app::zlib app::dr_codecs)
