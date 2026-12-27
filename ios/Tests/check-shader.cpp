#include "../WirelessCam/Camera/CameraKernels.metal"

int main() {
    float4 u[9]={};
    u[8]={1,1,0,0};
    u[0]={1000,1000,0,0};
    u[3]={400,400,600,400};
    u[4]={300,580,700,580};
    u[5]={500,500,500,720};
    u[6]={1,0,500,600};
    u[7]={200,400,120,0};
    auto point = [&](float x,float y){ return samplePoint(float2(x,y),u); };
    auto near = [](float x,float y){return std::abs(x-y)<0.001f;};
    for (int y=0;y<=1000;y+=5) for(int x=0;x<=1000;x+=5) {
        auto p=point(x,y);
        assert(p.x==x && p.y==y);
    }
    u[1].w=1;
    u[2].x=1;
    assert(point(300,580).x < 300 && point(700,580).x > 700);
    assert(near(point(300,580).x+point(700,580).x,1000));
    u[2]={0,1,0,0};
    assert(point(424,400).x<424 && point(576,400).x>576);
    assert(point(400,400).x==400 && point(600,400).x==600);
    u[2]={0,0,1,0};
    assert(point(525,500).x>525 && point(475,500).x<475);
    assert(point(500,500).x==500);
    u[2]={0,0,0,1};
    auto longer=point(500,720);
    u[2].w=-1;
    auto shorter=point(500,720);
    assert(longer.y<720 && shorter.y>720 && near(longer.y+shorter.y,1440));
    assert(point(500,600).y==600);
    for (float sign: {-1.f,1.f}) {
        u[2]={1,1,1,sign};
        for (int y=0;y<1000;y+=3) for (int x=0;x<1000;x+=3) {
            auto p=point(x,y), dx=point(x+1,y)-p, dy=point(x,y+1)-p;
            assert(std::isfinite(p.x) && std::isfinite(p.y));
            assert(dx.x*dy.y-dx.y*dy.x>0); // No local folds at maximal settings.
            if (x<110 || x>890 || y<150 || y>930) assert(p.x==x && p.y==y);
        }
    }
    u[1]={};
    float4 out{};
    texture2d<float,access::sample> source{1000,1000,nullptr};
    texture2d<float,access::write> dest{1000,1000,&out};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.1505f)&&near(out.g,.7205f));
    u[0].z=1;
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.8495f)&&near(out.g,.7205f));
    u[0].z=0;u[0].w=1;
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.1505f)&&near(out.g,.2795f));
    u[0].w=0;
    u[8]={1,1,90,0};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.7205f)&&near(out.g,.8495f));
    u[8]={1,1,270,0};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.2795f)&&near(out.g,.1505f));
    u[8]={1,1,180,0};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.8495f)&&near(out.g,.2795f));
    u[8]={.31640625f,1,90,0};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(out.r==0 && out.g==0 && out.b==0 && out.a==1);
    u[8]={1,256.f/81.f,90,0};
    cameraFrame(source,dest,u,uint2{150,720});
    assert(near(out.r,.5f+.2205f*81.f/256.f)&&near(out.g,.8495f));
    u[8]={1,1,0,0};
    float4 tone{.70f,.48f,.39f,1};
    source.color=&tone;
    u[1]={1,1,1,0};
    cameraFrame(source,dest,u,uint2{500,500});
    assert(out.r>tone.r && out.g>tone.g && out.b>tone.b);
    tone={.05f,.15f,.8f,1};
    cameraFrame(source,dest,u,uint2{500,500});
    assert(out.r==tone.r&&out.g==tone.g&&out.b==tone.b);
    std::puts("PASS CPU kernel math: framing, letterboxing, bypass, all four face sliders, both chin directions, monotone map, flips and skin mask");
}
