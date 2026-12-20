import AppKit
import SwiftUI
import ArchiveClient

typealias LocalState<Value> = State<Value>
func paint(_ v: Int, alpha:Double = 1) -> Color {
    Color(.sRGB,red:Double(v>>16 & 255)/255, green:Double(v>>8 & 255)/255, blue:Double(v & 255)/255,opacity:alpha)
}
let ink = paint(0x132E4A)
let secondary = paint(0x526B82)
let accent = paint(0x007BD2)
let aqua = paint(0x65F6FF)
let muted = paint(0xEAF1F7)

func line(_ p:[CGPoint],_ close:Bool = false) -> Path {
    var s=Path()
    guard let start=p.first else {return s}
    s.move(to:start)
    for q in p.dropFirst() {s.addLine(to:q)}
    if close {s.closeSubpath()}
    return s
}

struct Slant: Shape {
    var cut: CGFloat=10
    func path(in r:CGRect) -> Path {
        line([.init(x:r.minX+cut,y:r.minY),.init(x:r.maxX,y:r.minY),
              .init(x:r.maxX-cut,y:r.maxY),.init(x:r.minX,y:r.maxY)],true)
    }
}

struct LightMark: Shape {
    func path(in r:CGRect) -> Path {
        let w=r.width/2,h=r.height/2
        var s=Path()
        s.move(to:.init(x:w,y:0))
        for p in [CGPoint(x:2*w,y:h),CGPoint(x:w,y:2*h),CGPoint(x:0,y:h),CGPoint(x:w,y:0)] {
            s.addQuadCurve(to:p,control:CGPoint(x:w,y:h))
        }
        return s
    }
}

/// Original landscape for the click test. Vector art, no live screen or network.
struct Sky: View {
    let dark: Bool
    var body:some View {
        Canvas { ctx,size in
            let w=Double(size.width), h=Double(size.height)
            let night = [0x040E27,0x09234B,0x0E4483,0x2277BC,0x79E1FF]
            let day = [0x1977EF,0x269EFF,0x47C7FF,0x9FE8FF,0xE4FCFF]
            let stops=zip(dark ? night:day,[0.0,0.45,0.652,0.85,1.0]).map{ Gradient.Stop(color:paint($0.0),location:$0.1) }
            ctx.fill(Path(CGRect(origin:.zero,size:size)),with:.linearGradient(.init(stops:stops),startPoint:.zero,endPoint:.init(x:w*0.14,y:h)))
            func noise(_ n:Int) -> Double {
                let s=sin(Double(n)*77.39+14.75)*10577.26
                return s-floor(s)
            }
            let white=Color.white
            let light=dark ? paint(0x80DFFF) : white
            let horizon=h*0.885
            if dark {
                for i in 0..<142 {
                    let x=w*noise(i*5), y=h*0.78*noise(i*5+1)
                    let r=0.26+0.8*noise(i*5+2)
                    ctx.fill(Path(ellipseIn:.init(x:x-r,y:y-r,width:2*r,height:2*r)),
                             with:.color(white.opacity(0.19+0.64*noise(i*5+3))))
                    if i%28 == 0 {
                        ctx.fill(LightMark().path(in:.init(x:x-3.2,y:y-5.4,width:6.4,height:10.8)),with:.color(light.opacity(0.9)))
                    }
                }
            }
            // A pair of fine high-altitude vapour trails.
            for offset in [0.0,2.5] {
                let x=w*0.76, y=h*0.25+offset
                let streak=line([.init(x:x,y:y),.init(x:w+2,y:0.106*h+offset),
                                 .init(x:w+2,y:h*0.106+offset+1.8)],true)
                ctx.fill(streak,with:.linearGradient(.init(colors:[white.opacity(dark ? 0.84:1),white.opacity(0.1)]),
                                                    startPoint:.init(x:x,y:y),endPoint:.init(x:w,y:h*0.106)))
            }
            // Distant orbital track behind clouds and city.
            var orbit=ctx
            orbit.translateBy(x:w*0.13,y:h*0.35)
            orbit.rotate(by:.degrees(-29))
            for (scale,width,alpha) in [(1.0,1.35,0.36),(1.045,0.6,0.36),(0.975,0.52,0.25)] {
                let ww=w*0.99*scale, hh=h*0.455*scale
                let ellipse=Path(ellipseIn:CGRect(x:-ww/2,y:-hh/2,width:ww,height:hh))
                orbit.stroke(ellipse,with:.color(light.opacity(alpha)),lineWidth:width)
            }
            for i in [0.19,0.21,0.235,1.34,1.375,1.4,1.42] {
                let cx=0.495*w*cos(i),cy=0.2275*h*sin(i)
                orbit.stroke(line([.init(x:cx*0.976,y:cy*0.976),.init(x:cx*1.012,y:cy*1.012)]),
                             with:.color(white.opacity(0.52)),lineWidth:1.0)
            }
            // Broken cloud banks, some rim-lit. Keep the centre open.
            for band in 0..<3 {
                let j=Double(band)
                let top=dark ? [0x3857A1,0x477BC0,0x6EC2EC][band] : [0xECFBFF,0xFFFFFF,0xFFFFFF][band]
                let shade=dark ? [0x133670,0x215793,0x4699D1][band] : [0x89DAFC,0x9DE3FF,0xCAECFF][band]
                var clouds=Path(), rims=Path()
                for n in 0..<75 {
                    let x=Double(n-6)*w/61
                    let amp=(0.1 + 0.90*pow(abs(x/w-0.47)*2,2))
                    let y=h*(0.764+j*0.055) - amp*(0.065+noise(n+band*10)*0.08)*h
                    let a=21 + 33*noise(n*7+band)
                    let b=a*(0.18 + 0.5*amp)
                    let rect=CGRect(x:x-a,y:y,width:a*2,height:b*2)
                    clouds.addEllipse(in:rect)
                    rims.addEllipse(in:rect.offsetBy(dx:1.1,dy:-1.45))
                    clouds.addRect(.init(x:x-a*0.86,y:y+b*0.95,width:1.72*a,height:h-y))
                }
                ctx.fill(rims,with:.color(paint(top,alpha:0.78)))
                ctx.fill(clouds,with:.linearGradient(.init(colors:[paint(top),paint(shade)]),
                                                    startPoint:.init(x:0,y:h*(0.59+j*0.055)),endPoint:.init(x:0,y:h*(0.8+j*0.06))))
            }

            // Receding skyline, antennae and illuminated windows.
            for layer in 0...2 {
                let d=Double(layer)
                let fg=paint((dark ? [0x305D9B,0x183969,0x0B1C3E] : [0x83C9F1,0x5C9CD4,0x296698])[layer])
                let side=paint((dark ? [0x306DAB,0x255185,0x132D55] : [0xA8E9FD,0x81C2EC,0x4989BD])[layer])
                var x = -5.0
                for i in 0..<60 {
                    if x>=w {break}
                    let k=i*9+layer*142
                    let width=floor((7 + 16*noise(k+1))*(1+0.52*d))
                    let y=floor(horizon+h*0.043*d-h*(0.02+0.125*noise(k)*(1-0.11*d)))
                    ctx.fill(Path(CGRect(x:x,y:y,width:width+1,height:h-y)),with:.color(fg))
                    ctx.fill(Path(CGRect(x:x,y:y,width:width*0.26,height:h-y)),with:.color(side))
                    if noise(k+2)>0.54 {
                        ctx.fill(Path(.init(x:x+width*0.28,y:y-4,width:width*0.47,height:4)),with:.color(fg))
                        let mast = 6+noise(k+3)*23
                        ctx.fill(Path(.init(x:x+width*0.51,y:y-mast,width:0.8,height:mast)),with:.color(fg))
                    }
                    for row in 0..<12 where row*6+Int(y)<Int(h) {
                        let yy=y+4+Double(row)*6
                        for col in 0..<Int(width*0.60/5) where noise(2320+k+row*11+col*3)>0.59 {
                            let lights=dark ? (noise(row*66+col+k)>0.92 ? paint(0xFFE7A6):paint(0x7DD9FF)) : white
                            ctx.fill(Path(.init(x:x+width*0.31+Double(col)*5,y:yy,width:2,height:2.6)),
                                     with:.color(lights.opacity(0.28+noise(k+row)*0.55)))
                        }
                    }
                    x+=width
                }
            }
            // A fine antenna in the foreground, with loose catenary cables.
            let wire=paint(dark ? 0x09142B:0x2A5B88)
            let poleX=w*0.873, poleY=h*0.627
            ctx.fill(Path(.init(x:poleX-2,y:poleY,width:4.1,height:h-poleY)),with:.color(wire))
            for offset in [8.0,21.0] {
                let y=poleY+offset
                ctx.fill(Path(.init(x:poleX-20,y:y,width:40,height:1.7)),with:.color(wire))
                for a in [-14.0,14.0] {
                    ctx.fill(Path(.init(x:poleX+a-1,y:y-4,width:2.0,height:5.0)),with:.color(wire))
                    var cable=Path()
                    cable.move(to:.init(x:poleX+a,y:y-4))
                    if a<0 {
                        cable.addQuadCurve(to:.init(x:w*0.41,y:h*0.857+offset),control:.init(x:w*0.68,y:h*0.823+offset))
                    } else {
                        cable.addQuadCurve(to:.init(x:w+1,y:y-21),control:.init(x:w*0.968,y:y-7))
                    }
                    ctx.stroke(cable,with:.color(wire.opacity(0.83)),lineWidth:0.84)
                }
            }
            ctx.fill(Path(.init(x:0,y:h*0.78,width:w,height:h*0.22)),
                     with:.linearGradient(.init(colors:[paint(0x071839,alpha:0),paint(0x081C39,alpha:0.8)]),
                                          startPoint:.init(x:0,y:h*0.78),endPoint:.init(x:0,y:h)))
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}
