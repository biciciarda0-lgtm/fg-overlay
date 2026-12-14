#pragma once
#include <windows.h>
#include <algorithm>

namespace lf {
// Only the output thread touches this state. A grant belongs to the chain,
// not the ticket. Keep it across reseeds, deadlines and STILL_DRAWING.
struct OutputCredit {
    HANDLE handle=nullptr;
    bool held=false;
    int acquire(){
        if(!held){
            DWORD r=WaitForSingleObject(handle,0);
            if(r==WAIT_TIMEOUT)return 3;
            if(r!=WAIT_OBJECT_0)return -2;
            held=true;
        }
        return 1;
    }
    void presented(){held=false;}
};

struct Wake {
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    Wake(){if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);}
    ~Wake(){if(timer)CloseHandle(timer);if(event)CloseHandle(event);}
    void signal(){if(event)SetEvent(event);}

    // Producer/stop wins ties. Only a selected credit handle consumes a
    // signal. A timer or capture wake never implies permission to Present.
    int wait(UINT us,OutputCredit* credit){
        if(!event)return -1;
        if(credit&&credit->held)return 2;
        us=(std::min)(us,20000u);
        LARGE_INTEGER due{};due.QuadPart=-10LL*us;
        bool armed=us&&timer&&SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE);
        HANDLE handles[3]={event};
        DWORD count=1;
        if(credit)handles[count++]=credit->handle;
        if(armed)handles[count++]=timer;
        DWORD r=WaitForMultipleObjects(count,handles,FALSE,armed?INFINITE:(us+999)/1000);
        if(armed&&r!=WAIT_OBJECT_0+count-1)CancelWaitableTimer(timer);
        if(r==WAIT_OBJECT_0)return 1;
        if(credit&&r==WAIT_OBJECT_0+1){credit->held=true;return 2;}
        if(r==WAIT_TIMEOUT||(armed&&r==WAIT_OBJECT_0+count-1))return 0;
        return -1;
    }
};
}
