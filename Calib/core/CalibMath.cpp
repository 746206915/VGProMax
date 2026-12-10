#include "CalibMath.h"

namespace calib {

bool solveSymmetric(const double* matrix,const double* rhs,int count,double* result) {
    if(count<=0||count>32)return false;
    double lower[32*32]{};
    for(int row=0;row<count;++row)for(int col=0;col<=row;++col){
        double value=matrix[row*count+col];
        for(int k=0;k<col;++k)value-=lower[row*count+k]*lower[col*count+k];
        if(row==col){if(!(value>0.0)||!std::isfinite(value))return false;lower[row*count+col]=std::sqrt(value);}
        else lower[row*count+col]=value/lower[col*count+col];
    }
    double y[32]{};
    for(int row=0;row<count;++row){double value=rhs[row];for(int k=0;k<row;++k)value-=lower[row*count+k]*y[k];y[row]=value/lower[row*count+row];}
    for(int row=count-1;row>=0;--row){double value=y[row];for(int k=row+1;k<count;++k)value-=lower[k*count+row]*result[k];result[row]=value/lower[row*count+row];}
    return true;
}

bool invertSymmetric(const double* matrix,int count,double* inverse) {
    if(count<=0||count>32)return false;
    std::vector<double> rhs(count),column(count);
    for(int col=0;col<count;++col){std::fill(rhs.begin(),rhs.end(),0.0);rhs[col]=1.0;if(!solveSymmetric(matrix,rhs.data(),count,column.data()))return false;for(int row=0;row<count;++row)inverse[row*count+col]=column[row];}
    return true;
}

bool solveLeastSquares(const std::vector<double>& matrix,const std::vector<double>& rhs,
                       int rowCount,int columnCount,double* result) {
    if(rowCount<columnCount||columnCount<=0||columnCount>16||
       matrix.size()<static_cast<size_t>(rowCount)*columnCount||rhs.size()<static_cast<size_t>(rowCount))return false;
    double normal[16*16]{},projected[16]{};
    for(int row=0;row<rowCount;++row)for(int col=0;col<columnCount;++col){
        const double value=matrix[static_cast<size_t>(row)*columnCount+col];
        projected[col]+=value*rhs[row];
        for(int other=0;other<columnCount;++other)normal[col*columnCount+other]+=value*matrix[static_cast<size_t>(row)*columnCount+other];
    }
    return solveSymmetric(normal,projected,columnCount,result);
}

void numericJacobian(const ResidualFunction& residual,int residualCount,int parameterCount,
                     const double* parameters,double stepScale,std::vector<double>& jacobian) {
    jacobian.resize(static_cast<size_t>(residualCount)*parameterCount);
    std::vector<double> plus(parameters,parameters+parameterCount),minus=plus;
    std::vector<double> residualPlus(residualCount),residualMinus(residualCount);
    for(int col=0;col<parameterCount;++col){
        const double step=std::max(std::abs(parameters[col]),1.0)*stepScale;
        plus[col]=parameters[col]+step;minus[col]=parameters[col]-step;
        residual(plus.data(),residualPlus.data());residual(minus.data(),residualMinus.data());
        for(int row=0;row<residualCount;++row)jacobian[static_cast<size_t>(row)*parameterCount+col]=(residualPlus[row]-residualMinus[row])/(2.0*step);
        plus[col]=minus[col]=parameters[col];
    }
}

LmReport levenbergMarquardt(const ResidualFunction& residual,int residualCount,int parameterCount,
                            double* parameters,const LmOptions& options) {
    LmReport report{};
    if(residualCount<=0||parameterCount<=0||parameterCount>16||residualCount<parameterCount)return report;
    std::vector<double> current(residualCount),trial(residualCount),jacobian,normal(parameterCount*parameterCount),scaled(parameterCount*parameterCount),gradient(parameterCount),step(parameterCount),trialParams(parameters,parameters+parameterCount);
    auto cost=[](const std::vector<double>& values){double out=0;for(double value:values)out+=value*value;return out;};
    residual(parameters,current.data());double currentCost=cost(current),lambda=options.initialLambda;
    for(int iteration=0;iteration<options.maxIterations;++iteration){
        report.iterations=iteration+1;numericJacobian(residual,residualCount,parameterCount,parameters,1e-7,jacobian);
        std::fill(normal.begin(),normal.end(),0.0);std::fill(gradient.begin(),gradient.end(),0.0);
        for(int row=0;row<parameterCount;++row){
            for(int col=0;col<parameterCount;++col)for(int k=0;k<residualCount;++k)normal[row*parameterCount+col]+=jacobian[static_cast<size_t>(k)*parameterCount+row]*jacobian[static_cast<size_t>(k)*parameterCount+col];
            for(int k=0;k<residualCount;++k)gradient[row]-=jacobian[static_cast<size_t>(k)*parameterCount+row]*current[k];
        }
        bool accepted=false;
        for(int attempt=0;attempt<40&&!accepted;++attempt){
            scaled=normal;
            for(int i=0;i<parameterCount;++i){const double diagonal=normal[i*parameterCount+i];scaled[i*parameterCount+i]=diagonal+lambda*(diagonal>0?diagonal:1.0);}
            if(!solveSymmetric(scaled.data(),gradient.data(),parameterCount,step.data())){lambda*=10;continue;}
            double stepNorm=0,parameterNorm=0;
            for(int i=0;i<parameterCount;++i){trialParams[i]=parameters[i]+step[i];stepNorm+=step[i]*step[i];parameterNorm+=parameters[i]*parameters[i];}
            residual(trialParams.data(),trial.data());const double trialCost=cost(trial);
            if(!(trialCost<currentCost)){lambda*=10;if(lambda>1e18)break;continue;}
            const double relative=(currentCost-trialCost)/std::max(currentCost,1e-300);
            std::copy(trialParams.begin(),trialParams.end(),parameters);current=trial;currentCost=trialCost;lambda=std::max(lambda*0.1,1e-15);accepted=true;
            if(relative<options.costTolerance||std::sqrt(stepNorm)<options.stepTolerance*(std::sqrt(parameterNorm)+options.stepTolerance)){report.converged=true;goto done;}
        }
        if(!accepted)break;
    }
done:
    report.cost=currentCost;report.rms=std::sqrt(currentCost/residualCount);
    return report;
}

} // namespace calib
