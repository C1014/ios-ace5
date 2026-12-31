/*
 * metal_names.h: the Metal names NativeMetal's front end uses that an iPhoneOS 16.5 SDK does not have (the system it runs on, iOS 27, does).
 * Names and numbers only, for the compiler: nothing here is an implementation. Included before everything else (-include).
 */
#ifndef HAKIOS_METAL_NAMES_H
#define HAKIOS_METAL_NAMES_H
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

typedef NS_ENUM(NSUInteger, MTLBindingAccess) { MTLBindingAccessReadOnly = 0, MTLBindingAccessReadWrite = 1, MTLBindingAccessWriteOnly = 2 };
typedef NS_ENUM(NSInteger, MTLShaderValidation) { MTLShaderValidationDefault = 0, MTLShaderValidationEnabled = 1, MTLShaderValidationDisabled = 2 };
typedef NS_ENUM(NSInteger, MTLBufferSparseTier) { MTLBufferSparseTierNone = 0 };
typedef NS_ENUM(NSInteger, MTLTextureSparseTier) { MTLTextureSparseTierNone = 0 };
#define MTLDataTypeBFloat ((MTLDataType)121)
#define MTLDataTypeBFloat2 ((MTLDataType)122)
#define MTLDataTypeBFloat3 ((MTLDataType)123)
#define MTLDataTypeBFloat4 ((MTLDataType)124)
#define MTLLanguageVersion3_1 ((MTLLanguageVersion)((3 << 16) + 1))
#define MTLAttributeStrideStatic NSUIntegerMax

@protocol MTLAllocation <NSObject>
@property (readonly) NSUInteger allocatedSize;
@end

@interface MTLResidencySetDescriptor : NSObject <NSCopying>
@property (nullable, copy, nonatomic) NSString *label;
@property (nonatomic) NSUInteger initialCapacity;
@end

@protocol MTLResidencySet <NSObject>
- (void)addAllocation:(nonnull id<MTLAllocation>)allocation;
- (void)commit;
@end

__attribute__((weak_import)) /* (iOS 27 has the class; the SDK linked against does not) */
@interface MTLFunctionReflection : NSObject
@end

/* (said of the front end's own class, which has it further down in its file) */
@class NMV2CommandBuffer;
@interface NSObject (HakiosMetalNames)
- (void)useResidencySet:(nonnull id<MTLResidencySet>)residencySet;
@end
#endif
