/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/* Compiled with ARC. Works with Apple's Foundation, and with GNUstep on libobjc2 */
#import <Foundation/Foundation.h>

#if !__has_feature(objc_arc)
#    error "compile with -fobjc-arc"
#endif

typedef struct ShapeSize
{
    double width, height;
} ShapeSize;
typedef struct ShapeBox
{
    double x, y, width, height;
} ShapeBox;

static int g_alive = 0;

@protocol ShapeDelegate
- (int)shapeValue:(id)shape;
- (NSString *)shapeTitle:(id)shape;
@end

@interface Shape : NSObject
@property(nonatomic) ShapeSize size;
@property(nonatomic) int tag;
@property(nonatomic, strong) id friend;
@property(nonatomic, strong) id<ShapeDelegate> delegate;
+ (int)alive;
+ (Shape *)unit;
+ (Shape *)newSquare:(double)side;
- (instancetype)initWithWidth:(double)w height:(double)h;
- (double)area;
- (double)doubled;
- (ShapeBox)box;
- (const char *)label;
- (int)apply:(int (^)(int))block to:(int)v;
- (id)make:(id (^)(void))block;
- (NSString *)ask;
- (NSUInteger)countOf:(NSArray *)list;
@end

@implementation Shape
+ (int)alive
{
    return g_alive;
}
+ (Shape *)unit
{
    return [[Shape alloc] initWithWidth:1 height:1];
}
+ (Shape *)newSquare:(double)side
{
    return [[Shape alloc] initWithWidth:side height:side];
}
- (instancetype)initWithWidth:(double)w height:(double)h
{
    if ((self = [super init]))
    {
        g_alive++;
        _size = (ShapeSize){w, h};
    }
    return self;
}
- (void)dealloc
{
    g_alive--;
}
- (double)area
{
    return _size.width * _size.height;
}
- (double)doubled
{
    return [self area] * 2;
}
- (ShapeBox)box
{
    return (ShapeBox){1, 2, _size.width, _size.height};
}
- (const char *)label
{
    return "shape";
}
- (int)apply:(int (^)(int))block to:(int)v
{
    return block(v);
}
- (id)make:(id (^)(void))block
{
    return block();
}
- (NSString *)ask
{
    return [NSString stringWithFormat:@"%@=%d",
                                      [self.delegate shapeTitle:self],
                                      [self.delegate shapeValue:self]];
}
- (NSUInteger)countOf:(NSArray *)list
{
    return list.count;
}
@end
