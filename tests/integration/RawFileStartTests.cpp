// A file shows its original picture while the AI effects initialize in the
// background (EngineController::setRawFileStartEnabled), then switches to them.
// Needs an NVIDIA GPU with the DLSS/NR runtimes beside the executable.
//   veyra_raw_file_start_tests <video> <short video> <new log dir>
#include "veyra/engine/EngineController.h"
#include "veyra/Log.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

int wmain(int argc,wchar_t** argv){
    using namespace veyra::engine;
    using Clock=std::chrono::steady_clock;
    if(argc<4)return 2;
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    std::filesystem::create_directories(argv[3]);
    veyra::Logger::instance().openFile((std::filesystem::path(argv[3])/L"engine.log").wstring());
    veyra::Logger::instance().setConsoleEnabled(false);
    HWND window=CreateWindowExW(0,L"STATIC",L"Raw file start",WS_OVERLAPPEDWINDOW,0,0,1180,780,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    ShowWindow(window,SW_SHOWNOACTIVATE);
    int failures=0;
    {
        EngineController engine;engine.setVolume(0,true);engine.setRawFileStartEnabled(true);
        const auto pump=[]{MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
            std::this_thread::sleep_for(std::chrono::milliseconds(4));};
        const auto wait=[&](auto predicate,double seconds=20){
            const auto deadline=Clock::now()+std::chrono::duration<double>(seconds);
            while(Clock::now()<deadline){pump();const auto s=engine.snapshot();if(s.failed)return false;if(predicate(s))return true;}
            return false;
        };
        const auto run=[&](double seconds){(void)wait([](const auto&){return false;},seconds);};
        const auto check=[&](bool ok,const char* label){
            const auto s=engine.snapshot();if(!ok)++failures;
            std::cout<<(ok?"PASS ":"FAIL ")<<label<<" frames="<<s.frames<<" position="<<s.position<<" loading="<<s.captureEnhancementLoading
                <<" applying="<<s.applying<<" nr="<<s.nrActive<<" x"<<s.applied.multiplier<<" failed="<<s.failed<<" transport="<<int(s.transport)<<std::endl;
        };
        PlayerOptions options;options.nr=true;options.fg=true;options.fgMultiplier=2;
        options.settings.nr=true;options.settings.multiplier=2;options.settings.frameGenerationBackend=FrameGenerationBackend::Dlss;
        const auto raw=[](const PlayerSnapshot& s){return s.frames>0&&s.captureEnhancementLoading&&!s.applied.nr;};
        const auto enhanced=[](const PlayerSnapshot& s){return !s.captureEnhancementLoading&&!s.applying&&s.applied.nr&&s.nrActive&&s.applied.multiplier==2;};
        const auto openRaw=[&](const wchar_t* path,const char* label){
            const auto start=Clock::now();const auto session=engine.snapshot().sessionId;
            engine.open(window,path,options);
            check(wait([&](const auto& s){return s.sessionId!=session&&raw(s);}),label);
            std::cout<<"  firstPictureMs="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<std::endl;
        };

        openRaw(argv[1],"original picture first");
        check(engine.snapshot().desired.nr&&engine.snapshot().desired.multiplier==2,"the requested effects are kept");
        const auto before=engine.snapshot();const auto beforeAt=Clock::now();
        check(wait(enhanced),"effects take over");
        run(1.5);
        {
            const auto s=engine.snapshot();const double wall=std::chrono::duration<double>(Clock::now()-beforeAt).count();
            std::cout<<"  media="<<s.position-before.position<<" wall="<<wall<<std::endl;
            check(std::abs(s.position-before.position-wall)<0.15,"the clock runs through the switch");
        }

        openRaw(argv[1],"reopen: original picture first");
        engine.pause(true);run(4.5);
        check(engine.snapshot().transport==TransportState::Paused,"paused while preparing");
        engine.pause(false);check(wait(enhanced),"effects after resume");

        openRaw(argv[1],"seek case opens");
        engine.seek(8);{const auto id=engine.snapshot().seekRequested;
        check(wait([&](const auto& s){return s.seekPresented>=id&&s.position>=7.5;},2),"seek while preparing");}
        check(wait(enhanced)&&engine.snapshot().position>=8,"effects after seek");

        openRaw(argv[1],"settings case opens");
        {auto s=engine.snapshot().desired;s.multiplier=1;engine.requestSettings(s);}
        check(wait([](const auto& s){return !s.captureEnhancementLoading&&!s.applying&&s.nrActive&&s.applied.multiplier==1;}),"settings changed while preparing");

        openRaw(argv[1],"paused settings case opens");
        engine.pause(true);run(.3);
        {auto s=engine.snapshot().desired;s.multiplier=1;engine.requestSettings(s);}
        run(3.5);check(engine.snapshot().transport==TransportState::Paused&&engine.snapshot().desired.multiplier==1,"settings changed while paused and preparing");
        engine.pause(false);
        check(wait([](const auto& s){return !s.captureEnhancementLoading&&!s.applying&&s.nrActive&&s.applied.multiplier==1;}),"they apply after resume");

        openRaw(argv[1],"effects-off case opens");
        {auto s=engine.snapshot().desired;s.nr=false;s.multiplier=1;engine.requestSettings(s);}
        check(wait([](const auto& s){return !s.captureEnhancementLoading&&!s.applying&&!s.nrActive&&!s.applied.nr;}),"effects turned off while preparing");
        {const auto frames=engine.snapshot().frames;check(wait([&](const auto& s){return s.frames>frames+20;},5),"keeps playing without effects");}

        openRaw(argv[1],"next-file case opens");
        openRaw(argv[1],"another file while preparing");
        check(wait(enhanced),"its effects take over");

        openRaw(argv[1],"stop case opens");
        {const auto start=Clock::now();engine.stop();const auto deadline=start+std::chrono::seconds(20);
        while(!engine.idle()&&Clock::now()<deadline)pump();check(engine.idle(),"stop while preparing");
        std::cout<<"  stopMs="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<std::endl;}

        openRaw(argv[2],"short file opens");
        check(wait([](const auto& s){return s.transport==TransportState::Ended;},8),"short file ends");
        run(3);engine.seek(0);engine.pause(false);
        check(wait([](const auto& s){return s.transport==TransportState::Playing&&s.position<1.5;},5),"short file replays");
        check(wait([](const auto& s){return s.nrActive&&s.applied.nr;},5),"effects on replay");

        engine.setRawFileStartEnabled(false);
        {const auto session=engine.snapshot().sessionId;engine.open(window,argv[1],options);bool sawRaw=false;
        check(wait([&](const auto& s){if(s.sessionId==session)return false;sawRaw=sawRaw||s.captureEnhancementLoading;return s.frames>0;})&&!sawRaw&&engine.snapshot().applied.nr,"disabled: opens with effects as before");}
        engine.stop();
        const auto deadline=Clock::now()+std::chrono::seconds(20);while(!engine.idle()&&Clock::now()<deadline)pump();
        check(engine.idle(),"stop");
    }
    DestroyWindow(window);CoUninitialize();
    std::cout<<"failures="<<failures<<std::endl;return failures?1:0;
}
