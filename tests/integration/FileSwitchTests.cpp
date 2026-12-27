// Opening one file after another with AI effects on: how long until the next
// file's first picture, and whether anything piles up over many switches.
// Needs an NVIDIA GPU with the NR runtime beside the executable.
//   veyra_file_switch_tests <folder> <new log dir>
// The folder holds a.mkv, b.mkv (same format), sdr.mp4, hdr.mp4 (other formats),
// pic.png and bad.mkv (not a video).
#include "veyra/engine/EngineController.h"
#include "veyra/Log.h"
#include <algorithm>
#include <chrono>
#include <dxgi1_4.h>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>
#include <wrl/client.h>

namespace {
// This process's video memory on the first adapter, in MiB.
uint64_t videoMemoryMiB(){
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;Microsoft::WRL::ComPtr<IDXGIAdapter3> memory;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))||FAILED(factory->EnumAdapters1(0,&adapter))||FAILED(adapter.As(&memory))||
       FAILED(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))return 0;
    return info.CurrentUsage>>20;
}
}

int wmain(int argc,wchar_t** argv){
    using namespace veyra::engine;
    using Clock=std::chrono::steady_clock;
    if(argc!=3)return 2;
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    const std::filesystem::path folder(argv[1]);
    std::filesystem::create_directories(argv[2]);
    veyra::Logger::instance().openFile((std::filesystem::path(argv[2])/L"engine.log").wstring());
    veyra::Logger::instance().setConsoleEnabled(false);
    HWND window=CreateWindowExW(0,L"STATIC",L"File switch",WS_OVERLAPPEDWINDOW,0,0,1180,780,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    ShowWindow(window,SW_SHOWNOACTIVATE);
    int failures=0;
    {
        EngineController engine;engine.setVolume(0,true);engine.setRawFileStartEnabled(true);
        const auto pump=[]{MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
            std::this_thread::sleep_for(std::chrono::milliseconds(2));};
        const auto wait=[&](auto predicate,double seconds=20){
            const auto deadline=Clock::now()+std::chrono::duration<double>(seconds);
            while(Clock::now()<deadline){pump();if(predicate(engine.snapshot()))return true;}
            return false;
        };
        const auto run=[&](double seconds){(void)wait([](const auto&){return false;},seconds);};
        const auto check=[&](bool ok,const std::string& label){
            const auto s=engine.snapshot();failures+=!ok;
            std::cout<<(ok?"PASS ":"FAIL ")<<label;if(!ok)std::cout<<" frames="<<s.frames<<" nr="<<s.nrActive<<" failed="<<s.failed<<" loading="<<s.captureEnhancementLoading;
            std::cout<<std::endl;
        };
        PlayerOptions effects;effects.nr=true;effects.fg=true;effects.fgMultiplier=2;
        effects.settings.nr=true;effects.settings.multiplier=2;effects.settings.frameGenerationBackend=FrameGenerationBackend::Fsr;
        const PlayerOptions plain;
        const auto open=[&](const wchar_t* name,const PlayerOptions& options){   // ms to the first picture, -1 on failure
            const auto start=Clock::now();const auto session=engine.snapshot().sessionId;
            engine.open(window,(folder/name).wstring(),options);
            const bool shown=wait([&](const auto& s){return s.sessionId!=session&&(s.frames>0||s.failed);});
            return shown&&!engine.snapshot().failed?std::chrono::duration<double,std::milli>(Clock::now()-start).count():-1.0;
        };
        const auto enhanced=[](const auto& s){return !s.captureEnhancementLoading&&!s.applying&&s.nrActive&&s.applied.nr;};
        const auto effectsMs=[&]{const auto start=Clock::now();return wait(enhanced)?std::chrono::duration<double,std::milli>(Clock::now()-start).count():-1.0;};
        const auto report=[](const char* label,std::vector<double> v){
            std::cout<<"  "<<label<<" ms:";for(const double x:v)std::cout<<' '<<int(x);
            std::ranges::sort(v);std::cout<<"  median "<<int(v[v.size()/2])<<std::endl;};

        std::vector<double> preparing,ready,effect;
        check(open(L"a.mkv",effects)>=0,"the first file opens");
        for(int i=0;i<6;++i){run(.8);preparing.push_back(open(i%2?L"a.mkv":L"b.mkv",effects));}
        report("next file while the effects are still loading",preparing);
        check(std::ranges::min(preparing)>=0,"every file opens while the effects load");
        effect.push_back(effectsMs());
        for(int i=0;i<5;++i){run(1);ready.push_back(open(i%2?L"a.mkv":L"b.mkv",effects));effect.push_back(effectsMs());}
        report("next file with the effects running",ready);
        report("effects ready after the first picture",effect);
        check(std::ranges::min(ready)>=0&&std::ranges::min(effect)>=0,"every file gets its effects");

        const auto change=[&](unsigned multiplier,bool nr,const char* label){
            auto s=engine.snapshot().desired;s.multiplier=multiplier;s.nr=nr;engine.requestSettings(s);
            const bool applied=wait([&](const auto& now){return !now.applying&&now.applied.multiplier==multiplier&&now.applied.nr==nr&&now.nrActive==nr;});
            const auto frames=engine.snapshot().frames;
            check(applied&&wait([&](const auto& now){return now.frames>frames+15;},5),label);
        };
        change(1,true,"frame generation off after a switch");change(2,true,"and on again");
        change(2,false,"NR off after a switch");change(2,true,"NR on again");

        const auto settled=[&]{run(1.5);return videoMemoryMiB();};
        const auto before=settled();
        for(int i=0;i<12;++i){
            if(open(i%2?L"a.mkv":L"b.mkv",effects)<0)check(false,"a file of the long run opens");
            if(i%3){run(.2);}else if(effectsMs()<0)check(false,"a file of the long run gets its effects");
        }
        check(effectsMs()>=0,"effects after many switches");
        const auto after=settled();
        std::cout<<"  video memory MiB before="<<before<<" after="<<after<<std::endl;
        check(after<=before+before/20+64,"video memory does not grow with switches");

        for(const auto* name:{L"sdr.mp4",L"hdr.mp4",L"a.mkv",L"hdr.mp4",L"sdr.mp4"}){
            const auto label=std::filesystem::path(name).string();
            check(open(name,effects)>=0&&effectsMs()>=0,"another format: "+label);
            run(.5);
        }
        check(open(L"hdr.mp4",effects)>=0&&open(L"a.mkv",effects)>=0&&open(L"hdr.mp4",effects)>=0&&effectsMs()>=0,"HDR and SDR switched while loading");
        check(open(L"a.mkv",plain)>=0&&!engine.snapshot().applied.nr,"effects off");
        run(.5);check(open(L"b.mkv",plain)>=0,"off to off");
        check(open(L"a.mkv",effects)>=0&&effectsMs()>=0,"effects on again");
        check(open(L"pic.png",effects)>=0,"an image");
        check(open(L"b.mkv",effects)>=0&&effectsMs()>=0,"a video after the image");
        check(open(L"bad.mkv",effects)<0,"a broken file fails");
        check(open(L"a.mkv",effects)>=0&&effectsMs()>=0,"a video after the broken file");
        (void)open(L"b.mkv",effects);run(.3);(void)open(L"bad.mkv",effects);
        check(open(L"a.mkv",effects)>=0&&effectsMs()>=0,"a broken file opened while loading");
        for(int i=0;i<8;++i){engine.open(window,(folder/(i%2?L"a.mkv":L"b.mkv")).wstring(),effects);run(.03*i);}
        check(wait(enhanced),"the last of a quick run of files plays with its effects");
        const auto frames=engine.snapshot().frames;
        check(wait([&](const auto& s){return s.frames>frames+30;},5),"and keeps playing");

        engine.stop();
        check(wait([&](const auto&){return engine.idle();}),"stop");
        std::cout<<"  video memory MiB when stopped="<<settled()<<std::endl;
        check(videoMemoryMiB()<before/2,"nothing is kept when no file follows");
    }
    DestroyWindow(window);CoUninitialize();
    std::cout<<"SWITCH failures="<<failures<<std::endl;return failures?1:0;
}
