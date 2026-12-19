// SPDX-License-Identifier: MIT
#include "real_audit.h"
#include <sstream>
#include "pacing.h"
#include <stdexcept>
#include <iostream>
using namespace qw;
void check(bool v){if(!v)throw std::runtime_error("real diagnostic invariant");}
int main(){
    for(unsigned fps:{30u,60u,90u,120u,144u}){
        Source s(72,true,true);s.uncapped=true;
        Plan p(72,144,false,true,false,false,false,false,false,false,false,true);
        Us t=1000000;
        for(unsigned i=0;i<600;++i,t+=period(fps)){
            check(s.accept(t,t)==Source::Take::frame);
            check(p.take({s.serial,t,t},t,false)!=Admission::generate);
            check(p.action(t,0)==Kind::real);
            p.result(Kind::real,Draw::ok,t+400);
        }
        check(s.accept(t-period(fps),t)==Source::Take::invalid);
    }
    Source s(72,true,true);s.uncapped=true;
    Us t=1000000;
    for(unsigned i=0;i<600;++i){check(s.accept(t,t)==Source::Take::frame);t+=period(68+i%23);}
    t+=200000;check(s.accept(t,t)==Source::Take::frame);check(s.jumped);
    Plan p(72,144,false,true,false,false,false,false,false,false,false,true);
    check(p.take({1,t,t},t,false)==Admission::seed);
    check(!p.acceptsCapture());check(p.action(t+p.lifetime(),0)==Kind::expired);
    check(p.acceptsCapture());
    // Package A checks
    for(Us stall:{adaptiveMaxSpan,Us(200000)}){
        Source src(72,true,true);src.uncapped=true;
        check(src.accept(t,t-5000)==Source::Take::frame);
        check(src.accept(t+stall+1,t+stall+1)==Source::Take::frame&&src.jumped);
        check(src.accept(t+stall,t+stall+2)==Source::Take::invalid);
    }
    for(Us gpu:{18000,35000}){
        Plan x(72,144,true,true,false,false,false,false,true,true,true,true);
        check(x.take({1,t,t},t,true)==Admission::seed);
        x.result(Kind::real,Draw::ok,t+400);
        Us b=t+period(72);
        check(x.take({2,b,b},b,true)==Admission::generate);
        auto limit=x.expiry;
        check(!x.prioritizeReal(b+100,false));
        check(x.prioritizeReal(b+1000,true)&&x.expiry==limit&&!x.mid);
        check(!x.acceptsCapture()&&x.action(b+1000,0)==Kind::real);
        x.result(Kind::real,Draw::ok,b+1400);
        Us c=b+period(72);
        check(c<b+gpu&&x.take({3,c,c},c,false)==Admission::pressure);
        check(x.action(c,2)==Kind::real);
        x.result(Kind::real,Draw::ok,c+400);
        check(x.last.id==3);
    }
    RealAudit audit(true);
    auto first=audit.begin(t,t+10),second=audit.begin(t+30,t+40);
    audit.finish(second,Outcome::focus,t+100);
    audit.finish(first,Outcome::shown,t+200,1);
    for(unsigned i=0;i<33000;++i)audit.finish(audit.begin(t,t),Outcome::limited,t);
    audit.begin(t,t);audit.close(t+500);
    check(audit.rows.size()==RealAudit::limit&&audit.omitted==33003-RealAudit::limit);
    std::ostringstream out;audit.write(out,t);
    check(out.str().find("reconciled=1")!=std::string::npos);
    audit.finish(first,Outcome::expired,t);
    check(audit.errors==1);
    std::cout<<"real diagnostic replay passed\n";
}
